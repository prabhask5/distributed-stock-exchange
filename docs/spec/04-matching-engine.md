# 04 — Matching engine

The engine is rewritten, not refactored. The original (`reference/original/matching-engine`, a liquibook-style design on `std::multimap<OrderPrice, shared_ptr<Order>>` with string order ids) is the behavioural reference for what features existed; spec 05 is the reference for how they must behave.

## Threads and data flow

```
DDS listener ─► SPSC ring ─► sequencer/journal ─► SPSC ring ─► engine thread ─► SPSC ring ─► publisher ─► DDS
 (per market partition)        (stamps, appends,                (matching, one     (encodes, writes
                                group-commits)                   per market group)  exec + md topics)
```

- **One engine thread owns a set of markets**; a market's books are touched by exactly one thread, so the matching code takes no locks. `DSE_ENGINE_THREADS` (default 1) splits the owned markets across threads.
- Rings are bounded single-producer single-consumer queues of fixed-size records (`SpscRing`: a power-of-two array allocated once, the two positions on cache lines of their own, no locks). A full input ring makes the listener reject new orders with `exchange busy` rather than block DDS; a full ring to a market's thread makes the sequencer hold what it has committed and stop taking inputs until there is room.
- **Idle strategy** `DSE_IDLE=spin|adaptive|park`. `adaptive` (default) looks 200 times, gives the processor up 20 times, then parks on a futex until whoever gives it work wakes it, so an idle engine on a shared server costs nothing; `spin` pins and busy-polls for the lowest latency on a dedicated core. A park ends by itself after 1 ms, so a wake lost to a race costs a bounded delay and a timer is noticed at most 1 ms late. `DSE_CPU_AFFINITY` pins threads.
- Timers (session schedule, band windows, halt expiry, GTD expiry) are inputs too. A market asks for a timer (its due session time and an id); the sequencer keeps the waiting timers, soonest first and in the order asked when due together, and when one is due stamps a `timer` input for its market, journaled and replayed like an order. The waiting timers are part of a snapshot; replaying a `timer` input takes that timer out of the set.

## Sequencer and journal

- Every input (order request, timer, administrative command) gets an `input_seq` (counting the market's inputs from 1) and a session timestamp from the sequencer, the only place that reads the clock. Outputs are numbered separately, by `market_seq` (spec 03); both are a function of the journal.
- The journal is one append-only sequence of records per engine in `DSE_DATA_DIR/journal/`. A record is 128 bytes: a CRC32C of the rest, a magic number, the market, `journal_seq` (counting the journal's records from 1), and the input exactly as it is in memory. Segment files of 256 MB (2,097,152 records) are named `journal-<first journal_seq>.seg`, allocated whole when made (so a commit never grows a file), and written with `pwrite` from a buffer allocated once. CRC32C uses the processor's instructions (SSE4.2, the arm64 CRC extension) and a table otherwise.
- **Group commit** (`DSE_JOURNAL_SYNC=batch`, the default): each turn the sequencer stamps everything that has arrived, up to 4,096 records, writes it and makes it durable with one `fdatasync`. A lone input is committed at once; under load the next batch fills while the previous one is being written, so the commits follow the disk and not the load. **An input is handed to its market's thread only after its batch is durable**, which is what "acknowledged means journaled" requires: nothing can be reported for an input that is not in the journal. `DSE_JOURNAL_SYNC=none` skips the `fdatasync`; it exists for benchmarks and previews and is logged loudly.
- **Snapshots:** at every session close (and every `DSE_SNAPSHOT_RECORDS`, default 5,000,000 records) the engine writes a snapshot of all books and order state, between two inputs: for each market its next `input_seq`, its counters, and per book the statistics and every open order in queue order; then the waiting timers. The file (`DSE_DATA_DIR/snapshots/snapshot-<journal_seq>.snap`, with a CRC32C) is written under a temporary name, synced and renamed, so it is whole or absent. The newest snapshot and the one before it are kept, and journal segments wholly before the older of the two are deleted.
- **Recovery:** load the newest snapshot whose checksum holds (an older one if the newest is damaged), then give every journal record after it to its market again, checking that the records follow on (`journal_seq`) and that each is its market's next input (`input_seq`). A snapshot that does not fit the engine's markets and instruments is an error.
- **Where the journal ends.** The first record that is not valid ends the journal if nothing valid lies a whole batch (4,096 records) further on: it is the batch that was being written when the process died, none of which was acknowledged, and what is left of it is wiped. If the record a batch further on is intact, the bad record was durable once and has been damaged: start-up stops with an error naming the file and the offset. So does a segment that is missing between others. Damage within the last 4,096 records of a journal cannot be told from a torn batch and is cut off.
- **Replay is exact.** Replaying a journal produces the outputs of the original run, one for one, and leaves the markets in a state that saves to the same bytes (`tests/engine/replay`).

## Book data structures

The matching core is the library `dse_engine` (`matching-engine/include/dse/engine/`): `types.hpp` (inputs and outputs), `bitmap.hpp`, `book.hpp` (pool, indexes, ladder) and `market.hpp` (the rules). It knows nothing of messaging or of the clock. Per symbol:

- **Price ladder.** Each side is a dense array of price levels, the *window*, indexed by the price's position on the instrument's tick grid (every valid price is one position from the next, across a change of tick size too) minus the window's base. The window has 4,096 levels by default (a multiple of 4,096), centred on the reference price; it is re-centred when the bands move (spec 05). Prices outside the window live in two lists per side, one below and one above, sorted by price then arrival; inserting there walks the list, which is acceptable because such prices are far from the market.
- **Occupancy bitmap** per side, one bit per level, with a summary bit per 64 levels: the next occupied level is found in the level's own word, then in its summary word, then by scanning the summary words. That scan has a scalar kernel, an AVX2 one (x86-64) and a NEON one (arm64); one binary carries those of its architecture and picks at start what the processor has. An SSE2 kernel was written and dropped: on the CI runner it took 34 ns for 64 summary words against 25 ns for the scalar loop and 10 ns for AVX2. With the default window the summary is a single word and no kernel runs; they matter for windows of many thousands of levels. `dse-bench-bitmap` measures them.
- **Level** = aggregate quantity, order count, and an intrusive doubly-linked FIFO of orders (head and tail handles).
- **Orders** live in a per-market pool of 128-byte records (two cache lines; what a sweep reads is in the first) indexed by a 32-bit handle. No per-order heap allocation after start-up; pool capacity `DSE_MAX_ORDERS` (default 4,000,000) is allocated and touched at start. A new order when the pool is full is rejected with `exchange busy`.
- **Indexes** are open-addressing hash tables of handles (four bytes a slot, never more than half full, linear probing, deletion by shifting back); the keys are read from the pool. One by exchange order id; one by (gateway, the gateway's order id), which is how a cancel sent right behind its order finds it. Both ids count up and the open orders are mostly the recent ones, so these two tables hash an id by its number: the open orders sit side by side in a stretch a few times the size of the book instead of all over a table sized for the most orders the engine can hold (measured: half again the throughput of a scattering hash, and half the median latency). One by account, holding the oldest of the account's open orders, which are linked in a ring in the order they were accepted (mass cancel, cancel on disconnect).
- **Stop orders** wait on per-side ladders of the same kind keyed by stop price.
- **All-or-none** orders rest in their level's FIFO like any other and are passed over by a sweep that cannot fill them entirely.

## Outputs

The engine emits what an input causes in the order it happens, execution reports and market data interleaved; `market_seq` numbers them in that order:

- A fill is three outputs: the resting order's report, the incoming order's report, the trade print. The execution price is the resting order's.
- A price level's update (its new aggregate quantity and order count; quantity 0 removes it) follows the event that changed it. A sweep reports each level once, when it has finished with that level.
- An order that rests is reported by its level; it has no report beyond its acceptance.
- Statistics come once, last, when the input traded.
- Stops that the input's trades reach enter after everything above, one after the other, each with its own fills and levels; statistics still come last.

Order identity: the engine assigns each accepted order a 64-bit exchange order id (the market id in the 16 high bits, a per-market counter from 1 below), so ids are unique across engines and stable across replay. Execution ids and trade ids count from 1 per market. A cancel or replace names its order by the gateway's id for it, or by the exchange's id when the request carries one (an order placed through another gateway); the account and the symbol must match, or the order is unknown. A request by exchange id for an id that was issued but is no longer open is `too late to cancel`; anything else that is not found is `unknown order`. The answer to a cancel goes to the gateway that asked.

## Administrative commands

Delivered on the orders topic from an authenticated operator tool (`dse-matching-engine admin …` over the health port, internal network only): halt or resume a symbol or market, change a band parameter, cancel all orders of an account, and end the trading day early. Each is journaled like any input.

## Acceptance criteria

- [ ] **Model-based test:** a deliberately simple reference matcher (`tests/engine/model`, plain `std::map`, obviously correct) and the engine process the same random streams (millions of operations across all order types, TIFs, replaces, cancels, phases and halts) and must emit identical outputs. Failing seeds are minimized and saved as regression cases. Done for continuous trading: `Differential.EngineAndModelAgreeOnRandomStreams` (1,280,000 inputs by default, with a check that every kind of outcome occurred), `Differential.SavedFailingStreamsAgreeNow` (`tests/engine/regressions/*.inputs`). Phases and halts come with them.
- [x] Invariant checks after every operation in debug builds: no crossed book outside auctions (all-or-none orders apart, which may rest across the spread), level aggregates equal the sum of their orders, bitmaps match levels, every resting order reachable from the id maps and its account. `Market::check_invariants`, run after every input in the `debug` preset and by the rule and differential tests.
- [x] Journal: kill the process at random points (including mid-write) in a loop; recovery always reaches the last durable state and replay is byte-identical. `JournalRecovery.AfterEveryKillTheJournalHoldsAllThatWasSaidToBeDurable` (25 kills of `dse-journal-writer`), `JournalTest.ATornLastBatchIsCutOffWhereverItTore` (every position of a torn batch, since a killed process cannot tear a write that the kernel completes), `JournalTest.*`, `Replay.*`, `Sequencer.*`.
- [x] No allocation on the hot path: a test allocator hook fails the benchmark run if the engine thread allocates after warm-up. `dse-bench-engine` counts allocations while it measures; `engine.allocations` in `budgets.toml` is 0.
- [ ] `adaptive` idle uses under 1 % of a core when no orders arrive (measured in the performance job).
- [x] Benchmarks in `budgets.toml` (spec 11) pass. The engine's rows: `engine.mixed.p50`, `engine.mixed.p99`, `engine.throughput`, `engine.journal.throughput`, `engine.replay`, `engine.allocations`, in the `budgets` stage.
