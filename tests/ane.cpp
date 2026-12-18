// SPDX-License-Identifier: Apache-2.0
#undef NDEBUG
#include "../src/linux/apple_ane.hpp"
#include <cassert>
#include <cstdlib>

int main() {
	using namespace AppleAne;
	using namespace std::chrono_literals;
	auto read = [](const char* text) {
		std::istringstream input(text);
		return parse(input);
	};
	const auto idle = read("jobs 3\nother future field\nbusy_ns 0\n");
	assert(idle && idle->jobs == 3 && !idle->busy_ns);
	for (auto text : {"busy_ns 1\n", "busy_ns 1\njobs -1\n", "busy_ns 2ms\njobs 2\n",
	                  "busy_ns 0\njobs 0\njobs 1\n", "busy_ns 1 2\njobs 0\n",
	                  "jobs 18446744073709551616\nbusy_ns 0\n"})
		assert(!read(text));

	Monitor monitor;
	auto t = Clock::time_point{};
	assert(!monitor.update(idle, t));
	auto rates = monitor.update(Counters{250'000'000, 3}, t += 500ms);
	assert(rates && rates->percent == 50 && rates->jobs_per_second == 0);
	rates = monitor.update(Counters{250'000'000, 6}, t += 2s);
	assert(rates && rates->percent == 0 && rates->jobs_per_second == 1.5);
	assert(monitor.update(Counters{750'000'000, 8}, t += 400ms)->percent == 100);
	assert(!monitor.update(Counters{750'000'000, 1}, t += 1s));
	assert(!monitor.update(Counters{0, 2}, t += 1s));
	assert(!monitor.update(idle, t));
	assert(!monitor.update({}, t += 1s));
	assert(!monitor.update(idle, t += 1s));
	assert(monitor.update(idle, t += 1s)->percent == 0);

	namespace fs = std::filesystem;
	auto temp = (fs::temp_directory_path() / "btop-ane-XXXXXX").string();
	assert(mkdtemp(temp.data()));
	const fs::path root(temp);
	assert(discover(root / "absent").empty());
	for (auto name : {"accel", "accel0", "accel2", "accel12", "accel1x", "card0"}) {
		const auto path = root / name / "device";
		fs::create_directories(path);
		if (path.parent_path().filename() != "accel0")
			std::ofstream(path / "ane_stats") << "busy_ns 0\njobs 0\n";
	}
	std::ofstream(root / "accel2/device/ane_stats") << "busy_ns 0\n";
	auto devices = discover(root);
	assert(devices.size() == 1 && devices.front() == root / "accel12/device/ane_stats");
	fs::remove_all(root);
}
