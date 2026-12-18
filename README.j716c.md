# Apple GPU, Neural Engine and memory bandwidth on Linux

Press **5** to toggle the first GPU, or include `gpu0` in `shown_boxes`.
Keep `apple` in `shown_gpus` (the default). The memory box works independently
of the GPU box.

## Aurora DRM

On `drm_aurora` and on `aurora` without the older memory ledger, btop reads
DRM client accounting from `/proc/*/fdinfo`. It counts each readable client
once. GPU load is the busiest engine's share of the interval, summed across
clients and capped at 100%. Engines can run concurrently. **Shmem used**
sums resident system memory reported by those clients. Buffers shared by
different clients may appear in both totals. Process permissions can limit
coverage. A clock appears when the driver reports a frequency.

## Apple Neural Engine

Press **6** on a Mac with one GPU to toggle the ANE panel, or add `gpu1`
to `shown_boxes`. btop assigns the ANE the next device slot after the
GPUs. Keep `apple` in `shown_gpus`. With the default settings the CPU box
also shows a brief ANE meter when the panel is closed.

The graph shows the percentage of elapsed time with ANE work in flight.
Overlapping jobs count once. **Jobs/s** counts completed submissions per
second and **Completed** counts submissions since driver bind, including
ones that reported errors. The ANE stays out of GPU averages. A missing
or reset sample shows **N/A** until two valid readings are available.

This uses the driver's readable `ane_stats` under `/sys/class/accel`.
The panel appears only when the driver exposes valid counters at startup.

## DRAM bandwidth

With a compatible Aurora driver, the CPU box shows a **DRAM BW** row below
the GPU and ANE rows: a meter and the estimated system-wide read + write rate
in decimal GB/s. Wider layouts show **R** and **W** separately. The meter is
full at the unified memory bandwidth Apple publishes for the chip, from a
table in btop, since the hardware reports no ceiling. On a Mac that is not in
the table, it is full at the highest rate seen since btop started, and never
below 50 GB/s. With the CPU box hidden, the bottom of the
memory box shows the rate instead. The estimate includes CPU, GPU and other
memory traffic. The driver samples one striped DRAM channel on M1 and M4 or one
memory controller plane on M5 Max. It scales the count by the number of
active channels or planes. Short bursts and uneven access can skew the
result.

Bandwidth requires a kernel with the `apple_mcc` perf PMU
([aurora-silicon/linux#6807](https://github.com/aurora-silicon/linux/pull/6807))
and the `CAP_PERFMON` capability on the btop binary:

```sh
sudo setcap cap_perfmon=ep /usr/bin/btop
```

System-wide memory traffic reveals what other processes are doing, so the
kernel only gives these counters to privileged readers, as it does for every
system-wide perf event. btop opens the two counters before it does anything
else and then gives the capability up. No btop setting is required. With the
capability on the binary, everyone who can run btop sees the system-wide rate
on its screen. A btop with a file capability also cannot be traced or dumped
by its user, and the C library ignores variables such as `LD_PRELOAD` for it.

btop reads the bytes read and written and the time the counters have run, and
divides the change in bytes by the change in time. **DRAM BW N/A** in the
memory box means that btop could not open the counters: the kernel lacks the
PMU or btop lacks the capability. If something else is using the hardware
counters, the rate stays at 0.0 GB/s and the kernel logs a warning. btop waits
60 ms at startup for a second reading, so the first frame already shows a
rate. The rate stays on screen at any update interval.

## Older Apple GPU interfaces

The GPU panel reads the driver's `gpu_memory` ledger. **Used** is
`user_committed + kernel_resident`, matching the driver's allocation budget;
**Limit** is the device-wide allocation ceiling. This is shared system RAM,
not dedicated VRAM, and it excludes imported buffers accounted by their
exporter. A zero ceiling means unlimited and is not plotted as a percentage.

On kernels exposing qualified `agx_stats`, utilization is
`util_device_percent`, accepted only when `utilisation_status` is `valid`.
Missing, stale, malformed and out-of-range readings display as unavailable,
not zero. The driver reports `stale` for about 10 ms whenever the GPU powers
up from a gate, so a stale read is retried for up to 20 ms, and a reading
still missing after that repeats the last value for up to two updates before
the panel shows unavailable. The utilization history is kept across
unavailable periods. Unqualified legacy counters are not interpreted.

On kernels that report the GPU's performance state (`pstate_status` other
than `unsupported`), the GPU box's title shows `achieved_frequency_hz` in
MHz while `pstate_status` is `valid`. A power-gated GPU has no clock and
reads `idle`. A clock missing while the GPU is busy is held for up to two
updates, as utilization is, and then reads `-- MHz`. Kernels that report no
performance state draw no clock. These interfaces do not supply power, temperature or DRAM traffic.

## Build and test on Linux

Build with GPU support enabled. The GPU and ANE panels require it.

```sh
cmake -S . -B build -DBTOP_GPU=ON -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```
