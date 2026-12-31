# Performance

What the exchange measures, the numbers it gets, and how to get them on your own machine. The budgets themselves, and what each row means, are in [Performance](architecture/performance.md); `budgets.toml` holds the limits CI enforces.

## Running the benchmarks

```bash
standards run budgets         # builds the release preset, runs every benchmark, compares with budgets.toml, as CI does
```

One benchmark at a time, inside the toolchain image (`deploy/toolchain.sh`), after `cmake --preset release && cmake --build --preset release`:

```bash
build/release/tests/dse-bench-engine                       # the engine in process: latency, throughput, journal, replay
build/release/tests/dse-bench-wire                         # what encoding a message costs ([Messaging](architecture/messaging.md))
tests/bench/e2e_latency.sh build/release session           # order to acknowledgement over shared memory
tests/bench/e2e_latency.sh build/release session-udp       # the same over UDP, as deployed
tests/bench/e2e_latency.sh build/release session-batch     # the same with the journal made durable
tests/bench/e2e_latency.sh build/release fix               # a FIX client's D to 8
tests/bench/ws_fanout.sh build/release                     # 10,000 WebSocket clients on one book
tests/bench/idle_cpu.sh build/release                      # what an idle engine costs
tests/bench/idle_memory.sh build/release                   # what the idle services hold
tests/bench/sim_load.sh build/release                      # the whole exchange with the simulator on
```

Each prints `<name> <value> <unit>` lines, the names of `budgets.toml`. `scripts/profile.sh` shows where the matching path spends its time (the functions it runs most, and a flame graph where `perf` is installed).

## Numbers

Two machines. **CI** is GitHub's `ubuntu-24.04` runner (4 vCPU x86-64, 16 GB), where `budgets.toml` is held; the runners come with several kinds of processor (AMD EPYC 7763, 9V74 and 9V45, Intel Xeon 6975P-C and 6973P-C), so its figures are the range over them. **Laptop** is the toolchain image in Docker Desktop on an Apple M1 (a Linux virtual machine of 8 arm64 processors and 4 GB): slower for everything that crosses processes, and its clock steps by about 41 ns, so its nanosecond figures are rounded to that.

| Measure | Budget | CI | Laptop |
|---|---|---|---|
| Engine in process, mixed workload, p50 / p99 | 120 ns / 900 ns | 40 to 100 ns / 410 to 811 ns | 84 ns / 583 ns |
| Engine throughput, journal `none` | ≥ 6,000,000/s | 6,400,000 to 12,700,000/s | 13,200,000/s (13,850,000/s with the profile) |
| Engine throughput, journal `batch` | ≥ 1,200,000/s | 1,240,000 to 3,400,000/s | |
| Journal replay | ≥ 5,000,000/s | 5,300,000 to 10,300,000/s | |
| Data service's store, messages recorded | ≥ 50,000/s | 59,000 to 120,000/s | |
| Wire encoding, execution report: encode / decode | informative | | 370 ns / 200 ns |
| Order to acknowledgement, session API, shared memory, p50 / p99 | 200 µs / 5 ms | 71 to 174 µs / 2.1 to 9.5 ms | 250 µs / 2.5 to 5 ms |
| The same over UDP, as deployed, p50 / p99 | 250 µs / 8 ms | 73 µs / 2.4 ms on the best runner; most do not carry the load | 290 µs / 3 to 7 ms |
| The same with journal `batch`, p99 | 10 ms | 2.2 to 14.6 ms | 29 ms (Docker Desktop's disk) |
| FIX `D` to `8`, p50 / p99 | 500 µs / 800 µs | 196 to 484 µs / 372 to 744 µs | 375 to 842 µs |
| Engine start to `ready`, empty journal | 1.9 s | 1.75 s | 1.8 s |
| Idle memory: engine / data service / gateway | 70 / 35 / 100 MB | 59 / 25 / 91 MB | 57 / 18 / 86 MB |
| 10,000 WebSocket clients: memory, fan-out p99 | 125 MB, 120 ms | 101 MB, 92 to 110 ms | 99 MB, 17 to 22 ms |
| The exchange with the simulator (3.0.5) | 25 % of a core, 450 MB | 11 % of a core, 374 MB (a virtual machine with two processors) | |

The end-to-end rows are the median of three runs of ten seconds each; a run times every order from when it was due, so a stall shows in every order behind it, and the first second is a warm-up that is not timed. The engine rows are the median of five runs.

## What the numbers say

- **The engine is not where an order's time goes.** Matching an order costs about 100 ns, and encoding it and its acknowledgement for DDS about 1 µs. The rest of an order's 75 to 250 µs is hand-offs: the gateway's thread to Fast DDS, Fast DDS's receiving thread in the engine, the engine's sequencer, its matching thread, its publisher, and the same back. Each is a thread that may be asleep. Threads that spin do not help where they share the processors: on a runner of four, with the three services and the load generator on it, spinning makes it worse (laptop: p50 824 µs with the engine spinning, 250 µs adaptive).
- **The 99th percentile is the host's.** On the laptop it moves between 2.5 and 10 ms from run to run with nothing changed, and a run in which the scheduler stalls the engine for 50 ms fills the load generator's 500 open orders and is refused orders (`e2e.session.refused`, held at 0).
- **Ten thousand clients are more than four processors serve at the pace of the market.** An update is ten thousand system calls to write and as many to read. The gateway therefore sends a book again only when its loops have finished with it, and what changed meanwhile is in one update: the clients get fewer, and each is current.
- **A new participant's first order waits for discovery.** The load generator is a new process, and its first order waits some 100 ms for the engine to be matched (the discovery client asks its server every 50 ms). The load generator sends one untimed order first and leaves the first second out of the timing, which a client of a gateway that is running never pays.
- **Profile-guided optimization** (the engine's image, `scripts/pgo.sh`): 5 % more throughput on the engine's benchmark, the median of seven runs each; the latency percentiles do not move beyond the clock's step.
- **Start.** Of an engine's 1.8 s, 1 s is its watch for another engine owning its markets and 0.5 s waiting for the list of markets to settle, both timed in rounds of discovery of 50 ms ([Topology](architecture/topology.md)).
