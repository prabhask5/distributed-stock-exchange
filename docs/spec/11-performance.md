# 11 — Performance

Efficiency is the first tie-breaker after correctness. Everything below is measured, and `budgets.toml` holds the numbers that CI enforces.

## Techniques expected

- **Engine:** the ladder, bitmaps and pools of spec 04; SIMD bitmap scans (AVX2 on x86-64, NEON on arm64, a scalar loop otherwise) chosen at run time, so one image runs on any CPU of its architecture; hot fields packed into one cache line per order; branch layout from profiles; no virtual calls in the matching loop (the original's `virtual on_fill`/`on_trade` hooks become a static output sink).
- **Messaging:** fixed-size wire types; SPSC rings between threads; batching of DDS writes per input; writer-side content filters so gateways receive only their execution reports.
- **Gateway:** glaze for JSON; market-data fan-out encodes an update once and sends the same bytes to every subscriber; conflation for slow clients; precompressed static files.
- **Build:** `-O3`, LTO, profile-guided optimization from the benchmark workloads for release images, `-fno-plt`, frame pointers kept for profiling. Release images are built for `linux/amd64` and `linux/arm64`.
- **Allocation:** mimalloc for the services as a whole; no allocation on the hot path at all (spec 04 test).

## Budgets (CI runner: GitHub `ubuntu-24.04`, 4 vCPU; numbers are maxima unless stated)

| Measure | Budget |
|---|---|
| Engine, in process, mixed workload (add 60 %, cancel 30 %, replace 5 %, marketable 5 %), per operation | p50 ≤ 150 ns, p99 ≤ 1 µs |
| Engine throughput, single thread, journal `none` | ≥ 5,000,000 operations/s |
| Engine throughput, journal `batch` | ≥ 1,000,000 operations/s |
| Order to acknowledgement, session API → engine → session, shared memory, journal `none`, 10,000 orders/s | p50 ≤ 300 µs, p99 ≤ 5 ms, no order refused |
| Same over UDP (`DSE_DDS_SHARED_MEMORY=off`) | p50 ≤ 400 µs, p99 ≤ 8 ms |
| Same with journal `batch` | p99 ≤ 10 ms |
| FIX `D` to `8` round trip, loopback, journal `none` | p50 ≤ 500 µs, p99 ≤ 2 ms |
| Journal replay | ≥ 2,000,000 records/s |
| Data service's store: execution reports, prints and statistics recorded | ≥ 30,000 messages/s |
| Start to `ready`, empty journal | ≤ 2 s |
| Idle CPU per service (simulator off), `adaptive` | ≤ 1 % of one core |
| Idle memory: engine (1,000,000 order pool) / data service / gateway | ≤ 150 MB / 100 MB / 150 MB |
| Gateway with 10,000 WebSocket clients on books (four event loops) | ≤ 400 MB, fan-out p99 ≤ 30 ms |
| Whole public deployment with the simulator at default rate | ≤ 1 core average, ≤ 1 GB total memory (`deployment.sim.*`, `tests/bench/sim_load.sh`: 13 % of a core and 310 MB measured) |
| Images (compressed): gateway / engine / data service | ≤ 150 / 100 / 100 MB |
| Warm image build of one component on a 6-core server (toolchain image cached) | ≤ 5 min |

The end-to-end rows are measured by `dse-loadgen` through the three binaries on one host (`tests/bench/e2e_latency.sh`; `scripts/bench.sh` prints them): orders due at fixed times, each timed from when it was due to its acknowledgement, so that a stall shows in every order it delays. The session row is the load generator's own session API at 10,000 immediate-or-cancel orders a second; the FIX row is one FIX client at 40 orders a second, within a session's rate. The first second of a run is a warm-up and is not timed: the load generator is a new participant, and its first orders wait for discovery with the engine, which a client of a gateway that is running never does. The UDP row is the same three binaries on one host kept off shared memory (`DSE_DDS_SHARED_MEMORY=off`), which is the path between containers without the network between them. `engine.start.ready` is timed in the same runs, from the engine's start with the data service running.

**The end-to-end budgets are not the first targets.** The spec first asked 50 µs and 250 µs of the session row, 150 µs and 1 ms over UDP, 3 ms with the journal and 150 µs of FIX. Measured, an order's time is not the engine's (about 100 ns to match and 1 µs to encode, spec 03) but the hand-offs between six threads in three processes, each of which may be asleep; on a runner of four processors shared by the three services and the load generator, the session row's median was 74 µs and its 99th percentile 2.2 ms, and making the engine spin made it worse (on a laptop's virtual machine the median went from 250 µs to 824 µs). The budgets are what that host holds with room for its noise, and `docs/performance.md` has the numbers each run gives.

The WebSocket row is measured by `tests/bench/ws_fanout.sh` (`gateway.ws.*` in `budgets.toml`): the three binaries, a book that changes some forty times a second (`dse-loadgen book`: resting orders placed and cancelled), and 10,000 clients of `dse-ws-fanout` each following that book. **Fan-out** is, for one `book.update`, the time from the first client having it to the last. Reading ten thousand sockets costs a test client what writing them costs the gateway, so one client in ten is timed (read the moment it has something, on threads of its own, and spread through the order the gateway sends in, the last connections included) and the rest are read five times a second. Measured in a laptop's virtual machine: **99 MB** resident with the 10,000 connected and the book changing (the idle gateway is 89 MB: a connection costs about a kilobyte), fan-out p50 9.5 ms and **p99 17 to 22 ms with four event loops** (`DSE_HTTP_THREADS=4`; three runs of 30 s, 600 updates each), and about 13 ms and 23 ms and more with the default two: a loop writes to its sockets one after another, a system call and nearly 4 µs a socket there, so the time to reach everyone is the sockets of the busiest loop. A gateway meant for thousands of clients is given a loop for every 2,500 or so; the budget is held at four. The row said 20 ms before anything was measured; it is 30 ms because the 99th percentile on one host, where the engine, the load and the ten thousand clients take the processors the gateway's loops want, falls on either side of 20 from run to run (ten-second runs gave 14 to 30 ms), and a budget is a number CI can hold. The median is well inside it.

The idle memory row is measured by `tests/bench/idle_memory.sh` (resident memory of the three binaries, left alone) and all three are in `budgets.toml`: the data service 18 MB, the gateway 86 MB with its default room for 65,536 open orders (`DSE_GATEWAY_MAX_ORDERS`, about a kilobyte an order), the engine 57 MB with the seed's three markets and room for 1,000,000 orders in each. **An engine's room for orders is address space, not memory, until orders fill it** (spec 04): it was 495 MB when the pool and its indexes were written at start (144 MB for each million orders of each market, so 1.7 GB with the defaults), and what it holds now follows the most orders that were open at a time, at about 150 bytes each (128 of pool, and three index slots). The row says nothing of a full engine: a million open orders in one market are 150 MB more. Nor of a busy one: each market keeps its last `DSE_RETRANSMIT_WINDOW` outputs of each stream for retransmission (spec 03), 100 MB a market once they are all there; the soak below is what holds an engine that has traded for hours.

The engine rows are measured by `dse-bench-engine` on a steady book: 16 symbols holding about 20,000 resting orders, the orders added leaving again by the cancels and by the marketable orders, which take about six resting orders each. Two million inputs are timed one by one after a warm-up; the throughput row is the same stream with no clock in the loop. The journal row puts the stream through the sequencer in one thread, each batch on disk (`fdatasync`) before the market sees it; the replay row reads that journal back into a fresh market.

Latency is recorded with HDR histograms using `rdtsc`-calibrated timestamps (or `clock_gettime` on arm64) and reported as p50/p99/p99.9/max. No latency is known more finely than the clock's step, so the benchmarks print it (`clock.resolution`) and a nanosecond budget counts as exceeded only by more than one step: a fraction of a nanosecond on the CI runner, about 40 ns in a virtual machine on Apple hardware, where the counter runs at 24 MHz. CI numbers are noisy: the budget job runs each benchmark several times and takes the median, and a separate informational report compares with the last `main` run and comments on the pull request when anything moves by more than 10 %.

## Tools

`tests/bench/` (Google Benchmark for micro, a load generator for end-to-end: `dse-loadgen` drives the session API, FIX or WebSocket at a fixed rate and records latency without coordinated omission), `scripts/bench.sh`, `scripts/profile.sh` (perf + flame graph), and `docs/performance.md` with current numbers and how to reproduce them on your own machine.

A benchmark prints one measurement per line, `<name> <value> <unit>`. `tests/bench/idle_cpu.sh` is one that runs the release services themselves: `engine.idle.cpu`, in thousandths of one processor. `scripts/bench.sh` builds the release preset, runs each budgeted benchmark five times (`DSE_BENCH_RUNS`), and `scripts/check-budgets.py` compares the medians with `budgets.toml`, where each budget is a `max` or a `min`; a budget without a measurement fails too. `scripts/ci.sh budgets` is that.

## Acceptance criteria

- [ ] Every row has a benchmark wired into `scripts/bench.sh` and `budgets.toml`; the `budgets` CI job fails when one is exceeded.
- [ ] `docs/performance.md` shows the measured numbers from the release build, with hardware and commands.
- [ ] A 5-hour soak (nightly workflow, within the hosted runners' 6-hour job limit; compressed schedule shortened to 30-minute days so it covers ten trading days, simulator plus synthetic human load) shows flat memory, no budget regressions and no errors.
