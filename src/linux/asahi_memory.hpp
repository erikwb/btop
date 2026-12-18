// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <charconv>
#include <istream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>

namespace AsahiMemory {

struct Sample {
	long long allocated;
	long long limit;
};

struct Activity {
	bool qualified = false;
	std::optional<long long> percent;
	// The kernel reports a performance state: "unsupported" is permanent.
	bool clock_supported = false;
	std::optional<long long> clock_mhz;
};

// Only consume the qualified G17 ABI. Legacy raw util1..4 have no validated
// percentage semantics. Missing, stale, malformed and out-of-range data are
// unavailable, never an idle (0%) sample.
inline Activity parse_activity(std::istream& input) {
	struct Field {
		explicit Field(const char* key) : key(key) {}
		const char* key;
		std::string text;
		bool seen = false, malformed = false;
	};
	Field fields[] = {Field("utilisation_status"), Field("util_device_percent"), Field("pstate_status"), Field("achieved_frequency_hz")};
	auto& [status, value, pstate_status, frequency] = fields;
	std::string line;
	while (std::getline(input, line)) {
		std::istringstream words(line);
		std::string key, text, extra;
		if (!(words >> key)) continue;
		for (auto& field : fields) {
			if (key != field.key) continue;
			if (field.seen || !(words >> text) || words >> extra) field.malformed = true;
			field.seen = true;
			field.text = text;
		}
	}
	const auto number = [](const Field& field, long long max) -> std::optional<long long> {
		long long result;
		const auto* end = field.text.data() + field.text.size();
		const auto [last, error] = std::from_chars(field.text.data(), end, result);
		if (!field.seen || field.malformed || error != std::errc{} || last != end || result < 0 || result > max)
			return std::nullopt;
		return result;
	};
	Activity result;
	if (input.bad()) return result;
	result.qualified = status.seen;
	if (!status.malformed && status.text == "valid") result.percent = number(value, 100);
	result.clock_supported = pstate_status.seen && !pstate_status.malformed && pstate_status.text != "unsupported";
	if (result.clock_supported && pstate_status.text == "valid")
		if (const auto hz = number(frequency, 100'000'000'000LL); hz && *hz > 0)
			result.clock_mhz = (*hz + 500'000) / 1'000'000;
	return result;
}

// Aurora's gpu_memory ledger admits user_committed + kernel_resident bytes.
// These are shared RAM allocations, not dedicated VRAM or engine utilization.
inline std::optional<Sample> parse(std::istream& input) {
	std::optional<long long> user, kernel, limit;
	std::string line;
	while (std::getline(input, line)) {
		std::istringstream fields(line);
		std::string key, value, extra;
		if (!(fields >> key)) continue;
		auto* dest = key == "user_committed" ? &user
			: key == "kernel_resident" ? &kernel
			: key == "limit" ? &limit : nullptr;
		if (!dest) continue; // Allow additional fields in future kernels.
		if (*dest || !(fields >> value) || fields >> extra) return std::nullopt;
		long long bytes;
		const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), bytes);
		if (error != std::errc{} || end != value.data() + value.size() || bytes < 0)
			return std::nullopt;
		*dest = bytes;
	}
	if (input.bad() || !user || !kernel || !limit
		|| *user > std::numeric_limits<long long>::max() - *kernel)
		return std::nullopt;
	return Sample{*user + *kernel, *limit};
}

} // namespace AsahiMemory
