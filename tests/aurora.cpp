// SPDX-License-Identifier: Apache-2.0
#undef NDEBUG
#include "../src/linux/apple_bandwidth.hpp"
#include "../src/linux/aurora_drm.hpp"
#include <cassert>
#include <cstdlib>
#include <fstream>

int main() {
	using namespace AuroraDrm;
	using namespace std::chrono_literals;
	auto read_client = [](const char* data) {
		std::istringstream input(data);
		return AuroraDrm::parse(input);
	};
	auto a = read_client("pos: 0\ndrm-driver: aurora-agx\ndrm-client-id: 7\n"
		"drm-engine-render: 500 ns\ndrm-engine-tiling: 100 ns\ndrm-engine-compute: 0 ns\n"
		"drm-curfreq-render: 1620000000 Hz\ndrm-resident-system: 241104 KiB\n");
	assert(a && a->clock_mhz == 1620 && a->resident == 241104 * 1024);
	auto b = read_client("drm-driver: aurora\ndrm-client-id: 8\ndrm-engine-fragment: 900 ns\n"
		"drm-engine-vertex: 200 ns\ndrm-resident-system: 49449600\n");
	assert(b && !b->clock_mhz && b->resident == 49449600);
	assert(!read_client("drm-driver: apple-drm\ndrm-client-id: 4\n"));
	assert(!read_client("drm-driver: aurora-agx\ndrm-client-id: -1\n"));
	assert(!read_client("drm-driver: aurora-agx\ndrm-client-id: 1\ndrm-client-id: 2\n"));
	auto bad = read_client("drm-driver: aurora-agx\ndrm-client-id: 4\ndrm-engine-render: 3 ms\n"
		"drm-resident-system: 9223372036854775807 MiB\ndrm-curfreq-render: 15 kHz\n");
	assert(bad && !bad->resident && !bad->busy_ns[0] && !bad->clock_mhz);
	Monitor monitor;
	auto t = Clock::time_point{};
	Clients clients;
	for (auto c : {*a, *a, *b}) clients.try_emplace(c.id, c);
	auto first = monitor.update(clients, t);
	assert(!first.percent && first.resident == *a->resident + *b->resident);
	*clients.at(7).busy_ns[0] += 250'000'000;
	*clients.at(8).busy_ns[0] += 50'000'000;
	*clients.at(7).busy_ns[2] += 200'000'000;
	assert(monitor.update(clients, t += 500ms).percent == 60);
	clients.erase(7);
	assert(monitor.update(clients, t += 1s).percent == 0);
	assert(!monitor.update({}, t += 1s).resident);
	assert(!monitor.update(clients, t += 1s).percent);
	clients.at(8).busy_ns = {0, {}, 0};
	assert(!monitor.update(clients, t += 1s).percent);
	clients.at(8).busy_ns[1] = 100;
	clients.at(8).busy_ns[0] = 2'000'000'000;
	assert(monitor.update(clients, t += 1s).percent == 100);

	namespace fs = std::filesystem;
	auto temp = (fs::temp_directory_path() / "btop-drm-XXXXXX").string();
	assert(mkdtemp(temp.data()));
	const fs::path root(temp);
	for (const auto name : {"card", "card0-DP-1", "renderD128", "card12"}) {
		const auto device = root / name / "device";
		fs::create_directories(device);
		std::ofstream(device / "dram_traffic") << "5 10 100 0\n";
	}
	assert(AppleBandwidth::find_traffic(root) == root / "card12/device/dram_traffic");
	fs::remove(root / "card12/device/dram_traffic");
	assert(AppleBandwidth::find_traffic(root).empty());
	fs::remove_all(root);
	assert(AppleBandwidth::find_traffic(root).empty());

	AppleBandwidth::Monitor bandwidth;
	auto sample = [&bandwidth](const char* values) {
		std::istringstream input(values);
		return bandwidth.update(AppleBandwidth::parse(input));
	};
	assert(!sample("5 10 100 0") && !bandwidth.restarted());
	assert(!sample("5 10 100 0") && !bandwidth.restarted()); // no rate to keep at startup
	auto rates = sample("5 500000010 125000000100 6250000000");
	assert(rates && (*rates)[0] == 250. && (*rates)[1] == 12.5);
	rates = sample("5 500000010 125000000100 6250000000"); // refresh faster than the driver
	assert(rates && (*rates)[0] == 250. && (*rates)[1] == 12.5 && !bandwidth.restarted());
	rates = sample("5 800000010 125000000100 6250000000");
	assert(rates && !(*rates)[0] && !(*rates)[1]);
	assert(!sample("5 900000010 0 0") && bandwidth.restarted()); // counter reset
	assert(!sample("6 900000020 40 0") && bandwidth.restarted()); // idle timeout or resume
	assert(!sample("6 900000020 40 0") && !bandwidth.restarted()); // next sample not ready
	rates = sample("6 900000030 16777256 0");
	assert(rates && (*rates)[0] == 1677721.6 && !(*rates)[1] && !bandwidth.restarted());
	rates = sample(""); // unreadable around suspend
	assert(rates && (*rates)[0] == 1677721.6 && !bandwidth.restarted());
	assert(sample("") && !sample("") && !bandwidth.restarted()); // gone after two
	rates = sample("6 900000040 16777256 10");
	assert(rates && !(*rates)[0] && (*rates)[1] == 1.); // same epoch after a failed read
	assert(!sample("7 900000050 0 0") && bandwidth.restarted());
	assert(!sample("6 900000040 -1 0"));
	assert(!sample("6 900000050 1 0 extra"));
	assert(!sample("6 900000060 18446744073709551616 0"));
	assert(!sample("6 900000070 1"));

	// The CPU box row: label, meter and rates always fill the room exactly.
	const std::array rates_gbs{540.04, 2.56};
	for (int room = 15; room <= 120; ++room) {
		const auto row = AppleBandwidth::row_layout(room);
		const auto text = AppleBandwidth::row_text(rates_gbs, row, room);
		const size_t used = AppleBandwidth::row_label.size() + (row.meter ? 1 + row.meter : 0) + text.size();
		assert(used == static_cast<size_t>(room));
		assert(row.meter == 0 || row.meter >= 3);
	}
	auto row = AppleBandwidth::row_layout(63);
	assert(row.split && row.meter == 27);
	assert(AppleBandwidth::row_text(rates_gbs, row, 63) == " 542.6 GB/s  R 540.0 W 2.6  ");
	row = AppleBandwidth::row_layout(27);
	assert(!row.split && row.meter == 8);
	assert(AppleBandwidth::row_text(rates_gbs, row, 27) == " 542.6 GB/s");
	assert(AppleBandwidth::row_text({1234.5, 0.}, row, 27) == "  1234 GB/s");
	row = AppleBandwidth::row_layout(18);
	assert(!row.meter && AppleBandwidth::row_text(rates_gbs, row, 18) == " 542.6 GB/s");
	row = AppleBandwidth::row_layout(15);
	assert(!row.meter && AppleBandwidth::row_text(rates_gbs, row, 15) == "    543G");

	// The meter is full at the highest rate seen, and idle traffic stays low.
	AppleBandwidth::Scale scale;
	assert(scale.percent(1.) == 2 && scale.percent(25.) == 50);
	assert(scale.percent(500.) == 100 && scale.percent(125.) == 25 && scale.percent(0.) == 0);
}
