// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <linux/capability.h>
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace AppleBandwidth {

// The kernel's apple_mcc PMU counts the bytes read from and written to DRAM,
// system-wide. Like every system-wide perf event, opening them needs
// CAP_PERFMON, which the package grants to btop.
inline constexpr std::string_view pmu_path = "/sys/bus/event_source/devices/apple_mcc";

struct Pmu {
	uint32_t type;
	uint64_t read_config, write_config;
	int cpu;
};

// An event description such as "event=0x1".
inline std::optional<uint64_t> parse_event(std::string_view text) {
	if (!text.starts_with("event=0x")) return {};
	text.remove_prefix(8);
	while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.remove_suffix(1);
	uint64_t config = 0;
	const auto [last, error] = std::from_chars(text.data(), text.data() + text.size(), config, 16);
	if (error != std::errc{} || last != text.data() + text.size()) return {};
	return config;
}

// The first number of a type file or of a CPU list such as "4-7".
inline std::optional<uint32_t> parse_first(std::string_view text) {
	uint32_t value = 0;
	const auto [last, error] = std::from_chars(text.data(), text.data() + text.size(), value);
	if (error != std::errc{} || last == text.data()) return {};
	return value;
}

inline std::optional<Pmu> find_pmu(const std::filesystem::path& root) {
	const auto text = [&root](const char* name) {
		std::ifstream input(root / name);
		std::string line;
		std::getline(input, line);
		return line;
	};
	const auto type = parse_first(text("type"));
	const auto cpu = parse_first(text("cpumask"));
	const auto read = parse_event(text("events/read_bytes"));
	const auto write = parse_event(text("events/write_bytes"));
	if (!type || !cpu || !read || !write) return {};
	return Pmu{*type, *read, *write, static_cast<int>(*cpu)};
}

struct Counters {
	uint64_t time_ns, read_bytes, write_bytes;
};

// What a read of the event group returns: the number of events, the time
// they have been counting, then one count each.
inline std::optional<Counters> parse_group(const std::array<uint64_t, 4>& group, size_t bytes) {
	if (bytes != sizeof group || group[0] != 2) return {};
	return Counters{group[1], group[2], group[3]};
}

// The two counters as one group, so that a read takes them at the same time.
class Reader {
	int leader = -1, member = -1;

	static int open_event(const Pmu& pmu, uint64_t config, int group) {
		perf_event_attr attr{};
		attr.size = sizeof attr;
		attr.type = pmu.type;
		attr.config = config;
		attr.read_format = PERF_FORMAT_GROUP | PERF_FORMAT_TOTAL_TIME_ENABLED;
		return syscall(SYS_perf_event_open, &attr, -1, pmu.cpu, group, PERF_FLAG_FD_CLOEXEC);
	}

public:
	Reader() = default;
	Reader(const Reader&) = delete;
	Reader& operator=(const Reader&) = delete;
	~Reader() { close(); }

	void close() {
		if (member >= 0) ::close(member);
		if (leader >= 0) ::close(leader);
		leader = member = -1;
	}

	// False without the PMU or without CAP_PERFMON.
	bool open(const std::filesystem::path& root) {
		close();
		const auto pmu = find_pmu(root);
		if (!pmu) return false;
		leader = open_event(*pmu, pmu->read_config, -1);
		if (leader >= 0) member = open_event(*pmu, pmu->write_config, leader);
		if (member < 0) close();
		return leader >= 0;
	}

	std::optional<Counters> read() const {
		std::array<uint64_t, 4> group{};
		if (leader < 0) return {};
		return parse_group(group, std::max<ssize_t>(0, ::read(leader, group.data(), sizeof group)));
	}
};

// Opening the counters is all the capability is for. Give it up afterwards,
// before any other thread starts. False if it is still held.
inline bool drop_perfmon() {
	__user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
	__user_cap_data_struct data[_LINUX_CAPABILITY_U32S_3]{};
	const uint32_t bit = 1u << (CAP_PERFMON % 32);
	auto& word = data[CAP_PERFMON / 32];
	const auto held = [&] { return ((word.effective | word.permitted | word.inheritable) & bit) != 0; };
	if (syscall(SYS_capget, &header, data)) return false;
	if (!held()) return true;
	word.effective &= ~bit;
	word.permitted &= ~bit;
	word.inheritable &= ~bit;
	if (syscall(SYS_capset, &header, data)) return false;
	return syscall(SYS_capget, &header, data) == 0 && !held();
}

class Monitor {
	// Counts over less than this are too noisy to show.
	static constexpr uint64_t min_interval_ns = 50'000'000;

	std::optional<Counters> previous;
	std::optional<std::array<double, 2>> rate;
	unsigned failed = 0;

public:
	// There is a first sample but no rate yet. One follows after a short wait.
	bool starting() const { return previous && !rate && !failed; }

	// One byte/ns is one decimal GB/s. The kernel's count of the time the
	// events have run accounts for irregular refreshes and for suspend. A
	// refresh that comes too soon after the last keeps its rate. So do up to
	// two failed reads.
	std::optional<std::array<double, 2>> update(std::optional<Counters> now) {
		if (!now) {
			if (++failed > 2) rate = {};
			return rate;
		}
		failed = 0;
		if (!previous || now->time_ns < previous->time_ns ||
		    now->read_bytes < previous->read_bytes || now->write_bytes < previous->write_bytes) {
			previous = now;
			return rate = {};
		}
		const uint64_t elapsed = now->time_ns - previous->time_ns;
		if (elapsed < min_interval_ns) return rate;
		const auto old = std::exchange(previous, now);
		return rate = std::array{static_cast<double>(now->read_bytes - old->read_bytes) / elapsed,
		                         static_cast<double>(now->write_bytes - old->write_bytes) / elapsed};
	}
};

// The DRAM row of the CPU box: the label, a meter and the total rate, with
// reads and writes split out when they fit. Field widths are fixed so the
// meter stays put while the rates change.
inline constexpr std::string_view row_label = "DRAM BW";

struct Row {
	int meter = 0;      // meter cells, 0 for none
	bool split = false; // separate read and write rates
};

inline Row row_layout(int room) {
	const int label = row_label.size();
	if (room >= label + 1 + 5 + 28) return {room - label - 1 - 28, true};
	if (room >= label + 1 + 3 + 11) return {room - label - 1 - 11, false};
	return {};
}

// Everything after the label and the meter, as wide as the room that is left.
inline std::string row_text(const std::array<double, 2>& gbs, Row row, int room) {
	const auto rate = [](double value, bool left = false) {
		char text[16];
		std::snprintf(text, sizeof text, value < 999.95 ? (left ? "%-5.1f" : "%5.1f") : (left ? "%-5.0f" : "%5.0f"),
		              std::min(value, 99999.));
		return std::string(text);
	};
	const double total = gbs[0] + gbs[1];
	std::string text = ' ' + rate(total) + " GB/s";
	if (row.split) text += "  R " + rate(gbs[0], true) + " W " + rate(gbs[1], true);
	if (row.meter) return text;

	const size_t width = std::max<int>(0, room - row_label.size());
	if (text.size() > width) {
		char compact[16];
		std::snprintf(compact, sizeof compact, " %.0fG", std::min(total, 99999.));
		text = compact;
	}
	if (text.size() > width) return std::string(width, ' ');
	return std::string(width - text.size(), ' ') + text;
}

// The unified memory bandwidth Apple publishes for each chip, in decimal GB/s.
// The kernel reports no ceiling, so this is the meter's full scale. A row
// applies when its name is in the machine's devicetree compatible list and
// the installed memory is within its limit. The first such row wins. Apple
// rates some chips lower in their smallest memory configuration, and the M5
// Pro, Max and Ultra share one chip name, so those go by board.
struct Rating {
	std::string_view compatible;
	unsigned max_mem_gib; // 0 for any installed memory
	double gbs;
};

inline constexpr Rating ratings[] = {
	// Apple gives no figure for M1. This is LPDDR4X-4266 on a 128-bit bus,
	// which fits the ratios Apple quotes for later chips.
	{"apple,t8103", 0, 68},   // M1
	{"apple,t6000", 0, 200},  // M1 Pro
	{"apple,t6001", 0, 400},  // M1 Max
	{"apple,t6002", 0, 800},  // M1 Ultra
	{"apple,t8112", 0, 100},  // M2
	{"apple,t6020", 0, 200},  // M2 Pro
	{"apple,t6021", 0, 400},  // M2 Max
	{"apple,t6022", 0, 800},  // M2 Ultra
	{"apple,t8122", 0, 100},  // M3
	{"apple,t6030", 0, 150},  // M3 Pro
	{"apple,t6034", 0, 300},  // M3 Max, 14-core CPU
	{"apple,t6031", 0, 400},  // M3 Max, 16-core CPU
	{"apple,t6032", 0, 819},  // M3 Ultra
	{"apple,t8132", 0, 120},  // M4
	{"apple,t6040", 0, 273},  // M4 Pro
	{"apple,t6041", 40, 410}, // M4 Max, 36 GB
	{"apple,t6041", 0, 546},  // M4 Max
	{"apple,t8140", 0, 60},   // A18 Pro
	{"apple,t8142", 0, 153},  // M5
	{"apple,j714s", 0, 307},  // M5 Pro
	{"apple,j716s", 0, 307},
	{"apple,j873s", 0, 307},
	{"apple,k114s", 0, 307},
	{"apple,k116s", 0, 307},
	{"apple,j714c", 40, 460}, // M5 Max, 36 GB
	{"apple,j716c", 40, 460},
	{"apple,j775c", 40, 460},
	{"apple,k114c", 40, 460},
	{"apple,k116c", 40, 460},
	{"apple,j714c", 0, 614},  // M5 Max
	{"apple,j716c", 0, 614},
	{"apple,j775c", 0, 614},
	{"apple,k114c", 0, 614},
	{"apple,k116c", 0, 614},
	{"apple,j775d", 0, 1200}, // M5 Ultra
	{"apple,t8152", 20, 153}, // M6, 16 GB
	{"apple,t8152", 0, 170},  // M6
};

// compatible is the content of /proc/device-tree/compatible: names that each
// end in a NUL.
inline std::optional<double> rated_gbs(std::string_view compatible, uint64_t mem_bytes) {
	for (const auto& rating : ratings) {
		if (rating.max_mem_gib && mem_bytes > uint64_t{rating.max_mem_gib} << 30) continue;
		for (size_t start = 0; start < compatible.size();) {
			const size_t end = std::min(compatible.find('\0', start), compatible.size());
			if (compatible.substr(start, end - start) == rating.compatible) return rating.gbs;
			start = end + 1;
		}
	}
	return {};
}

// The meter's full scale is the chip's rating. The sampled estimate can
// briefly exceed it, so the meter clamps. A machine without a rating gets the
// highest rate seen so far, and the floor keeps idle traffic from filling it.
class Scale {
	double peak = 50;

public:
	int percent(double gbs, std::optional<double> rated = {}) {
		if (rated) return std::clamp<long>(std::lround(gbs * 100 / *rated), 0, 100);
		peak = std::max(peak, gbs);
		return std::clamp<long>(std::lround(gbs * 100 / peak), 0, 100);
	}
};

} // namespace AppleBandwidth
