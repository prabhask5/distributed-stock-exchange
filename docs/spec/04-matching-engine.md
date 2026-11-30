# 04 — Matching engine

The engine is rewritten, not refactored. The original (`reference/original/matching-engine`, a liquibook-style design on `std::multimap<OrderPrice, shared_ptr<Order>>` with string order ids) is the behavioural reference for what features existed; spec 05 is the reference for how they must behave.

## Threads and data flow

```
DDS listener ─► SPSC ring ─► sequencer/journal ─► SPSC ring ─► engine thread ─► SPSC ring ─► publisher ─► DDS
 (per market partition)        (stamps, appends,                (matching, one     (encodes, writes
                                group-commits)                   per market group)  exec + md topics)
```

- **One engine thread owns a set of markets**; a market's books are touched by exactly one thread, so the matching code takes no locks. `DSE_ENGINE_THREADS` (default 1) splits the owned markets across threads.
- Rings are bounded single-producer single-consumer queues of fixed-size records (cache-line aligned, no allocation). A full input ring makes the listener reject new orders with `exchange busy` rather than block DDS.
- **Idle strategy** `DSE_IDLE=spin|adaptive|park`. `adaptive` (default) spins briefly, then yields, then parks on a futex, so an idle engine on a shared server costs nothing; `spin` pins and busy-polls for the lowest latency on a dedicated core. `DSE_CPU_AFFINITY` pins threads.
- Timers (session schedule, band windows, halt expiry, GTD expiry) are inputs too: the sequencer injects `TimerFired` records so they are journaled and replayed like orders.

## Sequencer and journal

- Every input (order request, timer, administrative command) gets a `market_seq` and a session timestamp from the sequencer, the only place that reads the clock.
- The journal is an append-only file per engine in `DSE_DATA_DIR/journal/`: fixed-size binary records with a CRC32C each, segment files of 256 MB, written with `pwrite` from a pre-allocated buffer.
- **Group commit:** records are made durable with `fdatasync` in batches (`DSE_JOURNAL_SYNC=batch` default: at most every 1 ms or 4,096 records, whichever comes first). Outputs for an input are released to the publisher only after its batch is durable, which is what "acknowledged means journaled" requires. `DSE_JOURNAL_SYNC=none` exists for benchmarks and previews and is logged loudly.
- **Snapshots:** at every session close (and every `DSE_SNAPSHOT_RECORDS`, default 5,000,000 records) the engine writes a snapshot of all books and order state; journal segments older than the previous snapshot are deleted.
- **Recovery:** load the newest valid snapshot, replay the journal after it, verify the final `market_seq` and CRCs, then resume. A torn last record is truncated; a corrupt record in the middle stops start-up with an error naming the file and offset.
- **Replay is exact.** Replaying a journal produces byte-identical outputs to the original run (`tests/engine/replay`).

## Book data structures

Per symbol:

- **Price ladder.** Valid limit prices are bounded by the price bands (spec 05), so each side is a dense array of price levels indexed by `(price − ladder_base) / tick`, covering the band plus a margin, re-centred when the bands move (a rare O(levels) operation). Prices outside the ladder (only possible for resting GTC orders after a big move) live in a small sorted overflow structure.
- **Occupancy bitmap** per side, one bit per level; the best price is found with `std::countr_zero`/`countl_zero` over 64-bit words, and the next non-empty level by scanning words, with an AVX2 (and SSE2 fallback) path that tests 256 levels per instruction. A two-level summary bitmap keeps the scan short on sparse books.
- **Level** = aggregate quantity, order count, and an intrusive doubly-linked FIFO of orders (head and tail indexes).
- **Orders** live in a per-engine pool (struct-of-arrays where it helps the matching loop) indexed by a 32-bit handle; an open-addressing hash map from 64-bit exchange order id to handle gives O(1) cancel and replace. No per-order heap allocation after start-up; pool capacity `DSE_MAX_ORDERS` (default 4,000,000) is pre-faulted.
- **Stop orders** sit in per-side ladders keyed by stop price and are triggered by the last trade price (spec 05), in price then time order.
- All-or-none orders that cannot fill rest in the book but are skipped by the matching sweep, tracked in a per-side list so the sweep does not rescan them needlessly.

## Outputs

For each input the engine emits, in order: execution reports (new, partial fill, fill, cancelled, replaced, rejected, expired, trade-break if ever needed), then market-data updates (level changes with new aggregate quantity and count, trade prints, statistics, phase and imbalance messages). A trade produces one report per side, with the passive side's price as the execution price.

Order identity: the gateway's `(gateway_id, client_order_id)` maps to a 64-bit exchange order id that the engine assigns (market id in the high bits, a per-market counter below), so ids are unique across engines and stable across replay.

## Administrative commands

Delivered on the orders topic from an authenticated operator tool (`dse-matching-engine admin …` over the health port, internal network only): halt or resume a symbol or market, change a band parameter, cancel all orders of an account, and end the trading day early. Each is journaled like any input.

## Acceptance criteria

- [ ] **Model-based test:** a deliberately simple reference matcher (`tests/engine/model`, plain `std::map`, obviously correct) and the engine process the same random streams (millions of operations across all order types, TIFs, replaces, cancels, phases and halts) and must emit identical outputs. Failing seeds are minimized and saved as regression cases.
- [ ] Invariant checks after every operation in debug builds: no crossed book outside auctions, level aggregates equal the sum of their orders, bitmaps match levels, every resting order reachable from the id map.
- [ ] Journal: kill the process at random points (including mid-write) in a loop; recovery always reaches the last durable state and replay is byte-identical.
- [ ] No allocation on the hot path: a test allocator hook fails the benchmark run if the engine thread allocates after warm-up.
- [ ] `adaptive` idle uses under 1 % of a core when no orders arrive (measured in the performance job).
- [ ] Benchmarks in `budgets.toml` (spec 11) pass.
