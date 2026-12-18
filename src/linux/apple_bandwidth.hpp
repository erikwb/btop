// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <istream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace AppleBandwidth {

// Discover this independently of the GPU box and its build option.
inline std::filesystem::path find_traffic(const std::filesystem::path& root) {
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::directory_iterator it(root, ec), end;
	for (; !ec && it != end; it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (!name.starts_with("card") || name.size() == 4 ||
		    name.find_first_not_of("0123456789", 4) != std::string::npos) continue;
		auto file = it->path() / "device/dram_traffic";
		std::error_code error;
		if (fs::is_regular_file(file, error)) return file;
	}
	return {};
}

struct Counters {
	uint64_t epoch, time_ns, read_bytes, write_bytes;
};

inline std::optional<Counters> parse(std::istream& input) {
	Counters sample{};
	std::string token;
	for (auto field : {&sample.epoch, &sample.time_ns, &sample.read_bytes, &sample.write_bytes}) {
		if (!(input >> token)) return {};
		const auto end = token.data() + token.size();
		const auto [last, error] = std::from_chars(token.data(), end, *field);
		if (error != std::errc{} || last != end) return {};
	}
	if (input >> token || input.bad() || sample.time_ns < sample.epoch) return {};
	return sample;
}

class Monitor {
	std::optional<Counters> previous;
	std::optional<std::array<double, 2>> rate;
	bool restart = false;
	unsigned failed = 0;

public:
	// The last sample began a new sampling epoch, so it has no rate yet.
	// The driver's next sample, about a quarter second later, yields one.
	bool restarted() const { return restart; }

	// One byte/ns is one decimal GB/s. The hardware sample timestamp
	// accounts for irregular refreshes and time away from the memory panel.
	// The driver samples on its own period. A faster refresh sees the same
	// sample again and keeps the last rate. So do up to two failed reads,
	// as around suspend.
	std::optional<std::array<double, 2>> update(std::optional<Counters> now) {
		restart = false;
		if (!now) {
			if (++failed > 2) rate = {};
			return rate;
		}
		failed = 0;
		const auto old = std::exchange(previous, now);
		if (!old) return rate = {};
		if (old->epoch == now->epoch && old->time_ns == now->time_ns) return rate;
		if (old->epoch != now->epoch || now->time_ns < old->time_ns ||
		    now->read_bytes < old->read_bytes || now->write_bytes < old->write_bytes) {
			restart = true;
			return rate = {};
		}
		const double elapsed = now->time_ns - old->time_ns;
		return rate = std::array{(now->read_bytes - old->read_bytes) / elapsed,
		                         (now->write_bytes - old->write_bytes) / elapsed};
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
