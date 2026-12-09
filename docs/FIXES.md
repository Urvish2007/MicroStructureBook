# Fixes in this version

A review of the first version found **13 defects** that the original 40 tests did not catch. Every fix below has a regression test that fails on the old code. Before/after numbers were measured on the same 2-vCPU VM (GCC 13.3, Release) with small diagnostic programs and the demo.

| # | Defect | Before | After | Fix (where) |
|---|---|---|---|---|
| 1 | **LOBSTER path silently did nothing**: fixed book window `1,000,000 ± 50,000` vs. real prices around `5,000,000` | 182/182 adds rejected, book empty, backtest `n=0`, exit code 0 | 0 rejected, book populated | `FeedHandler::suggest_book_window()` sizes the window from the data; `OrderBook::reject_stats()` plus a warning (`main.cpp`) |
| 2 | **`FixedHashMap` tombstones**: `insert()` reused tombstones, so Empty slots disappeared and every lookup *miss* (one per `add_order`) walked the whole table. This was the real cause of the "69,000 ns" seen during benchmarking | add+cancel **47 ns → 50,000 ns** after 3M cycles | **~22 ns**, flat after 3M cycles | Backward-shift deletion, no tombstones (`FixedHashMap.hpp`) |
| 3 | `FixedHashMap::insert()` could store a **duplicate key**; `non_empty_fraction()` overcounted | key still found after erase; fraction = 45.8 (must be ≤ 1) | correct | same |
| 4 | **Race in the strategy loop**: if `feed_done` flipped between two loads after a failed pop, the *previous* message was processed again (e.g. a trade applied twice) | possible double processing | only popped messages are processed | `main.cpp` loop |
| 5 | **RiskEngine never saw fills**, and open orders did not count toward the limit | position stuck at 0; the limit could never trigger | fills and cancels are fed back; worst-case exposure is checked | `RiskEngine` (`on_cancel`, open exposure, fixed-size rate ring, no backwards-time underflow) |
| 6 | **SimulatedExchange kept every order ever** and scanned all of them on every trade; it also ignored the trade side and trade-throughs | 100k orders: **395 µs** per trade | **~2 ns** (finished orders removed) | `SimulatedExchange` (side matching, trade-through fills, queue clamp when orders ahead cancel, `last_fills()`, order expiry) |
| 7 | **Ladder walks**: the next best price and L2 snapshots scanned level by level; a side with fewer than 5 levels made `BookImbalance` scan ~50,000 levels | **127 µs** per call (thin book) | **52 ns** | `LevelBitmap` (two-level occupancy bitmap, clz/ctz); a hybrid snapshot walk keeps dense-book speed (21 ns) |
| 8 | **Latency measured wrong**: the clock started after the pop (queue wait excluded); percentiles reported bucket *lower* edges; RDTSCP had no LFENCE | tick-to-trade understated | per-stage numbers including `queue wait`; conservative upper-edge percentiles; `--rate` pacing; invariant-TSC check | `main.cpp`, `LatencyRecorder.cpp`, `TscClock.hpp` |
| 9 | **SyntheticGenerator broke price-time priority**: market orders hit a random resting order anywhere in the book | **95.9 %** of trades away from the touch | **0 %**; FIFO at the best price; no locked or crossed adds | `SyntheticGenerator` (per-price FIFO queues) |
| 10 | **Huge pages never used by the book**; spin loops had no `pause` | demo-only 4 MB arena | order pool in a pre-faulted `MAP_HUGETLB` arena (graceful fallback); `cpu_relax()` in every spin loop | `OrderBook::Config::use_huge_pages`, `PoolAllocator` external memory, `CpuRelax.hpp` |
| 11 | **Untrusted input**: `load_binary` trusted the file's count (huge `resize`; a truncated file gave zero-filled messages); LOBSTER parsing used `atoi`/`strtoll` (garbage became 0) | corrupt data accepted | strict `from_chars` parsing, size/count validation, `\r\n` support, malformed-line count | `FeedHandler.cpp` |
| 12 | **SCHED_FIFO busy-poll vs. Linux RT throttling**: with the default `sched_rt_runtime_us=950000`, the kernel pauses a 100 %-busy FIFO thread for ~50 ms every second | queue-wait p99 **36.7 ms** | **34 µs** (FIFO only when throttling is off, or with `--force-fifo`); the main thread drops FIFO before `fork()`; child and parent run on different cores | `main.cpp` |
| 13 | **`LB_TRACK_ALLOCATIONS` + ASan crashed every test** (nothrow/aligned `operator new` were not replaced, giving alloc-dealloc mismatches) | 64/64 fail | 64/64 pass; the whole strategy loop now makes **0 allocations** (pre-sized RiskEngine, exchange and backtest) | `AllocationCounter.cpp` |

Smaller fixes: `PoolAllocator` now placement-constructs objects (no UB from casting raw bytes); the multiprocess child flushes stdout before `_Exit()` and stops spinning if the parent dies; the 2.5 MB ring is heap-allocated instead of living on `main`'s stack; the feed waits until the strategy thread is ready.

New demo flags: `--rate N` (pace the feed), `--price-divisor D` (LOBSTER), `--no-huge-pages`, `--force-fifo`.

Each fix has a regression test that fails on the old code. Run `ctest --test-dir build --output-on-failure` to see them all pass.
