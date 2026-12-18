// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace AppleAne {
using Clock = std::chrono::steady_clock;

struct Counters {
	uint64_t busy_ns, jobs;
};

inline std::optional<Counters> parse(std::istream& input) {
	std::optional<uint64_t> busy, jobs;
	std::string line;
	while (std::getline(input, line)) {
		std::istringstream fields(line);
		std::string key, value, extra;
		if (!(fields >> key)) continue;
		auto* field = key == "busy_ns" ? &busy : key == "jobs" ? &jobs : nullptr;
		if (!field) continue;
		if (*field || !(fields >> value) || fields >> extra) return {};
		uint64_t number;
		const auto end = value.data() + value.size();
		const auto [last, error] = std::from_chars(value.data(), end, number);
		if (error != std::errc{} || last != end) return {};
		*field = number;
	}
	if (input.bad() || !busy || !jobs) return {};
	return Counters{*busy, *jobs};
}

inline std::vector<std::filesystem::path> discover(const std::filesystem::path& root) {
	namespace fs = std::filesystem;
	std::vector<fs::path> files;
	std::error_code ec;
	fs::directory_iterator it(root, ec), end;
	for (; !ec && it != end; it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (!name.starts_with("accel") || name.size() == 5 ||
		    name.find_first_not_of("0123456789", 5) != std::string::npos) continue;
		const auto file = it->path() / "device/ane_stats";
		std::ifstream input(file);
		if (parse(input)) files.push_back(file);
	}
	std::sort(files.begin(), files.end());
	return files;
}

struct Rates {
	long long percent;
	double jobs_per_second;
};

class Monitor {
	std::optional<Counters> previous;
	Clock::time_point last{};

public:
	// busy_ns already accounts for overlapping jobs and work still in flight.
	std::optional<Rates> update(std::optional<Counters> now, Clock::time_point time) {
		const auto old = previous;
		const auto elapsed = std::chrono::duration<double>(time - last).count();
		previous = now;
		last = time;
		if (!old || !now || elapsed <= 0 || now->busy_ns < old->busy_ns || now->jobs < old->jobs)
			return {};
		const auto busy = (now->busy_ns - old->busy_ns) / 1e9;
		return Rates{std::llround(std::min(100.0, 100.0 * busy / elapsed)),
		             (now->jobs - old->jobs) / elapsed};
	}
};
} // namespace AppleAne
