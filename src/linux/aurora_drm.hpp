// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <istream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>

namespace AuroraDrm {

struct Client {
	uint64_t id = 0;
	std::array<std::optional<uint64_t>, 3> busy_ns;
	std::optional<long long> resident;
	std::optional<unsigned> clock_mhz;
};

inline std::optional<Client> parse(std::istream& input) {
	Client client;
	bool driver = false, id = false;
	std::string line;
	while (std::getline(input, line)) {
		if (!line.starts_with("drm-")) continue;
		std::istringstream fields(line);
		std::string key, value, unit, extra;
		if (!(fields >> key >> value)) continue;
		if (key == "drm-driver:") {
			if (driver || (value != "aurora-agx" && value != "aurora") || fields >> extra) return {};
			driver = true;
			continue;
		}
		uint64_t number;
		const auto end = value.data() + value.size();
		auto [last, error] = std::from_chars(value.data(), end, number);
		if (error != std::errc{} || last != end) continue;
		fields >> unit;
		if (fields >> extra) continue;
		if (key == "drm-client-id:" && unit.empty()) {
			if (id) return {};
			id = true;
			client.id = number;
		} else if (key == "drm-resident-system:") {
			// DRM prints exact multiples in KiB/MiB and zero without a unit.
			const int shift = unit.empty() || unit == "B" ? 0 : unit == "KiB" ? 10 :
				unit == "MiB" ? 20 : unit == "GiB" ? 30 : -1;
			if (shift >= 0 && number <= (uint64_t(std::numeric_limits<long long>::max()) >> shift))
				client.resident = number << shift;
		} else if (unit == "ns") {
			if (key == "drm-engine-render:" || key == "drm-engine-fragment:") client.busy_ns[0] = number;
			if (key == "drm-engine-compute:") client.busy_ns[1] = number;
			if (key == "drm-engine-tiling:" || key == "drm-engine-vertex:") client.busy_ns[2] = number;
		} else if (unit == "Hz" && (key == "drm-curfreq-render:" || key == "drm-curfreq-fragment:") && number <= 100'000'000'000ULL) {
			// All engines share a clock. A gated GPU reports 0 Hz.
			client.clock_mhz = (number + 500'000) / 1'000'000;
		}
	}
	if (input.bad() || !driver || !id) return {};
	return client;
}

using Clients = std::unordered_map<uint64_t, Client>;
using Clock = std::chrono::steady_clock;

struct Sample {
	std::optional<long long> resident, percent;
	std::optional<unsigned> clock_mhz;
};

class Monitor {
	Clients previous;
	Clock::time_point last{};
public:
	Sample update(Clients current, Clock::time_point now) {
		Sample result;
		const auto elapsed = std::chrono::duration<double, std::nano>(now - last).count();
		std::array<double, 3> busy{};
		bool measured = false, have_memory = !current.empty();
		long long bytes = 0;
		for (const auto& [id, client] : current) {
			if (client.resident && *client.resident <= std::numeric_limits<long long>::max() - bytes)
				bytes += *client.resident;
			else have_memory = false;
			result.clock_mhz = std::max(result.clock_mhz, client.clock_mhz);
			auto old = previous.find(id);
			if (old == previous.end()) continue;
			for (size_t i = 0; i < busy.size(); ++i) {
				auto a = old->second.busy_ns[i], b = client.busy_ns[i];
				if (!a || !b || *b < *a) continue;
				busy[i] += *b - *a;
				measured = true;
			}
		}
		// Engines may overlap. Report the busiest engine over visible clients.
		if (measured && elapsed > 0)
			result.percent = std::llround(std::min(100., *std::max_element(busy.begin(), busy.end()) * 100 / elapsed));
		if (have_memory) result.resident = bytes;
		previous = std::move(current);
		last = now;
		return result;
	}
};

} // namespace AuroraDrm
