// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <istream>
#include <optional>
#include <string>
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

} // namespace AppleBandwidth
