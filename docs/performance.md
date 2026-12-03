# Performance

What the exchange measures, the numbers it gets, and how to get them on your own machine. The budgets themselves, and what each row means, are in [spec 11](spec/11-performance.md); `budgets.toml` holds the limits CI enforces.

## Running the benchmarks

Inside the toolchain image (`scripts/build-toolchain.sh` once):

```bash
scripts/bench.sh              # builds the release preset, runs every benchmark, compares with budgets.toml
scripts/bench.sh --report     # the same, without failing on a budget
scripts/ci.sh budgets         # what CI runs: the same as scripts/bench.sh
```

One benchmark at a time, after `cmake --preset release && cmake --build --preset release`:

```bash
build/release/tests/dse-bench-engine                       # the engine in process: latency, throughput, journal, replay
build/release/tests/dse-bench-wire                         # what encoding a message costs (spec 03)
tests/bench/e2e_latency.sh build/release session           # order to acknowledgement over shared memory
tests/bench/e2e_latency.sh build/release session-udp       # the same over UDP
tests/bench/e2e_latency.sh build/release session-batch     # the same with the journal made durable
tests/bench/e2e_latency.sh build/release fix               # a FIX client's D to 8
tests/bench/ws_fanout.sh build/release                     # 10,000 WebSocket clients on one book
tests/bench/idle_cpu.sh build/release                      # what an idle engine costs
tests/bench/idle_memory.sh build/release                   # what the idle services hold
tests/bench/sim_load.sh build/release                      # the whole exchange with the simulator on
```

Each prints `<name> <value> <unit>` lines, the names of `budgets.toml`. `scripts/profile.sh` shows where the matching path spends its time (the functions it runs most, and a flame graph where `perf` is installed).

## Numbers

Two machines. **CI** is GitHub's `ubuntu-24.04` runner (4 vCPU x86-64, 16 GB), where `budgets.toml` is held. **Laptop** is the toolchain image in Docker Desktop on an Apple M1 (a Linux virtual machine of 8 arm64 processors and 4 GB): slower for everything that crosses processes, and its clock steps by about 41 ns, so its nanosecond figures are rounded to that.

| Measure | Budget | CI | Laptop |
|---|---|---|---|
| Engine in process, mixed workload, p50 / p99 | 150 ns / 1 µs | within budget | 84 ns / 583 ns |
| Engine throughput, journal `none` | ≥ 5,000,000/s | within budget | 13,200,000/s (13,850,000/s with the profile) |
| Wire encoding, execution report: encode / decode | informative | | 370 ns / 200 ns |
| Order to acknowledgement, session API, shared memory, p50 / p99 | 300 µs / 5 ms | 74 µs / 2.2 ms (before this milestone) | 250 µs / 2.5 to 5 ms |
| The same over UDP, p50 / p99 | 400 µs / 8 ms | | 290 µs / 3 to 7 ms |
| The same with journal `batch`, p99 | 10 ms | | 29 ms (Docker Desktop's disk) |
| FIX `D` to `8`, p50 | 500 µs | 323 µs | 375 to 842 µs |
| Engine start to `ready`, empty journal | 2 s | | 1.8 s |
| Idle memory: engine / data service / gateway | 150 / 100 / 150 MB | | 57 / 18 / 86 MB |
| 10,000 WebSocket clients: memory, fan-out p99 | 400 MB, 30 ms | | 99 MB, 17 to 22 ms |
| The exchange with the simulator | 1 core, 1 GB | | 13 % of a core, 310 MB |

The end-to-end rows are the median of three runs of ten seconds each; a run times every order from when it was due, so a stall shows in every order behind it, and the first second is a warm-up that is not timed. The engine rows are the median of five runs.

## What the numbers say

- **The engine is not where an order's time goes.** Matching an order costs about 100 ns, and encoding it and its acknowledgement for DDS about 1 µs. The rest of an order's 75 to 250 µs is hand-offs: the gateway's thread to Fast DDS, Fast DDS's receiving thread in the engine, the engine's sequencer, its matching thread, its publisher, and the same back. Each is a thread that may be asleep. The spec's first targets (50 µs and 250 µs) assumed threads that spin; on a runner of four processors shared by the three services and the load generator, spinning made it worse (laptop: p50 824 µs with the engine spinning, 250 µs adaptive), so the budgets are what a host of that size holds.
- **The 99th percentile is the host's.** On the laptop it moves between 2.5 and 10 ms from run to run with nothing changed, and a run in which the scheduler stalls the engine for 50 ms fills the load generator's 500 open orders and is refused orders (`e2e.session.refused`, held at 0).
- **A new participant's first order waits for discovery.** The load generator is a new process, and its first order waited half a second for the engine to be matched; with the discovery client asking its server every 50 ms (it was 450 ms), it waits 100 ms. The load generator sends one untimed order first and leaves the first second out of the timing, which a client of a gateway that is running never pays.
- **Profile-guided optimization** (the engine's image, `scripts/pgo.sh`): 5 % more throughput on the engine's benchmark, the median of seven runs each; the latency percentiles do not move beyond the clock's step.
- **Start.** An engine's start was 3.2 s, of which 1.5 s were its watch for another engine owning its markets and 1 s waiting for the list of markets to settle. Both are timed in rounds of discovery, which are now 50 ms, so they are 1 s and 0.5 s (spec 02), and the start is 1.8 s.
