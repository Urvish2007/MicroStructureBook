# LatencyBook

**A low-latency limit order book and trading-signal engine in modern C++, measured down to the operating system.**

[![CI](https://github.com/Urvish2007/MicroStructureBook/actions/workflows/ci.yml/badge.svg)](https://github.com/Urvish2007/MicroStructureBook/actions/workflows/ci.yml)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
![Platform](https://img.shields.io/badge/platform-Linux-lightgrey)
![Tests](https://img.shields.io/badge/tests-64%20passing-brightgreen)
![License](https://img.shields.io/badge/license-MIT-blue)

---

## In 30 seconds

Stock exchanges publish a stream of messages: "new order", "order cancelled", "trade happened". A trading system has to rebuild the **order book** (all open buy and sell orders) from that stream, decide what to do, and act. It has to do this in **microseconds**, because faster firms get the trade.

LatencyBook is a complete, working version of that pipeline:

1. **Reads** market data, either real [LOBSTER](https://lobsterdata.com) files or a built-in simulator.
2. **Rebuilds** the order book with O(1) updates and no memory allocation while running.
3. **Computes** three trading signals taken from published research.
4. **Checks risk** and simulates where its own orders would sit in the exchange queue.
5. **Measures** how long every stage takes, and which operating-system feature each speed-up depends on.

| | |
|---|---|
| ⚡ **Speed** | ~0.6 µs per message end to end (p50); order-book update ≈ 0.2 µs |
| 🧠 **Memory** | **0** heap allocations in the whole hot loop, checked automatically in CI |
| 🔒 **Concurrency** | Lock-free hand-off between two pinned threads; ThreadSanitizer clean |
| ✅ **Quality** | 64 unit and stress tests; GCC + Clang; ASan, UBSan and TSan in CI |
| 🔍 **Debugging** | Found and fixed 13 real defects, each with a regression test ([details](docs/FIXES.md)) |

---

## How it works

![LatencyBook pipeline](docs/architecture-3d.svg)

**One message, step by step:**

1. **Feed Handler (thread 1)** reads the next message and stamps it with the CPU clock.
2. It drops the message into a **lock-free ring buffer**, the only place where the two threads meet. There is no mutex and no system call; uncontended, a push + pop costs about 1 ns.
3. **Thread 2** picks it up and updates the **order book**. Every price level sits in a plain array, so finding a level is just array indexing, and the best bid and ask are always known.
4. The three **signals** read the updated book: order-flow imbalance, book imbalance and microprice momentum.
5. A strong signal produces an order. The **risk engine** checks position and order-rate limits first; then the **simulated exchange** decides when the order would really fill, based on how many shares were ahead of it in the queue.
6. The time of each stage goes into a **latency histogram**, and the signals go into a **backtest** (hit rate, information coefficient, PnL).

### Words used in this README

| Term | Meaning |
|---|---|
| **Order book** | The list of all open buy orders (bids) and sell orders (asks), grouped by price |
| **L2 / L3** | L2 = total size at each price. L3 = every individual order, in arrival order |
| **Best bid / ask** | The highest buy price and the lowest sell price |
| **Latency** | Time from "message arrived" to "decision made" |
| **p50 / p99** | Median time, and the time that 99 % of messages beat (the "tail") |
| **Lock-free** | Threads share data without locks, so neither ever waits for the operating system |
| **Hot path** | The code that runs for every single message, so it must be as fast as possible |

---

## What each layer uses from the operating system

![LatencyBook layers](docs/layers-3d.svg)

| OS concept | Where it is used | Why it matters |
|---|---|---|
| **Threads and core pinning** | Feed and strategy threads pinned to separate CPUs (`sched_setaffinity`) | The OS never moves the hot thread, so its caches stay warm |
| **Real-time scheduling** | Optional `SCHED_FIFO`; turned on only when Linux RT throttling is off | Avoids a measured ~50 ms pause every second on default Linux settings |
| **Memory management** | Pool allocator, fixed-size hash map, 2 MB huge pages (`MAP_HUGETLB`) | No `malloc` in the loop; fewer TLB misses |
| **Synchronization** | Single-producer/single-consumer ring with cache-line padding | No locks, no false sharing between cores |
| **Timing** | `RDTSCP` + `LFENCE`, calibrated against the system clock | Nanosecond-level measurement with ~17 ns overhead |
| **IPC** | `fork()` + POSIX shared memory (`shm_open`, `mmap`) variant | Same pipeline across two separate processes |

---

## Results

Measured with `./scripts/run_benchmarks.sh` and the demo. The baseline comparisons were measured on the original development VM; the pipeline numbers on a 12-thread laptop under WSL2. Numbers vary by machine.

| What | Simple approach | LatencyBook | Gain |
|---|---|---|---|
| Allocate + free one order | `malloc`/`free` 9.81 ns | Pool allocator **1.76 ns** | 5.6× |
| Pass a message between threads | Mutex queue 38.4 ns | Lock-free ring **1.05 ns** | 36× |
| Wait for the next message | Blocking `read()` 232 ns | Busy-poll **21 ns** | 11× |
| Touch a 16 MB memory block (cold) | 4 KB pages 4.74 ms | 2 MB huge pages **0.75 ms** | 6.3× |
| Add + cancel an order | — | **18–22 ns**, flat even after 3 million orders | O(1) |
| Read best bid and ask | — | **0.55 ns** | O(1) |
| 10-level book snapshot | — | **21 ns** | — |
| Book-imbalance signal on a near-empty book | 127 µs (old ladder scan) | **52 ns** | ~2,400× |
| Full pipeline per message, p50 | — | **591 ns** (book 235 ns, signals 79 ns, risk 38 ns) | — |

---

## Quick start

**Requirements:** Linux (or Windows with WSL2), CMake 3.20+, GCC 11+ or Clang 14+. GoogleTest and Google Benchmark download automatically.

```bash
git clone https://github.com/Urvish2007/MicroStructureBook.git
cd MicroStructureBook
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure     # 64 tests

./build/latencybook_demo --rate 200000         # simulated market, 200k messages/second
./build/latencybook_demo --lobster data/sample_ticks.csv   # real-format LOBSTER data
```

<details>
<summary><b>On Windows? Use WSL2 (click to expand)</b></summary>

The project uses Linux system calls, so it does not build in plain PowerShell.

1. Open PowerShell **as Administrator** and run `wsl --install -d Ubuntu`, then restart.
2. Open **Ubuntu** from the Start menu and create a user.
3. Run `sudo apt update && sudo apt install -y build-essential cmake ninja-build git`.
4. Follow the commands above inside Ubuntu.

</details>

### Demo options

| Flag | What it does |
|---|---|
| `--messages N` | Number of simulated messages (default 200,000) |
| `--rate N` | Send N messages per second (without it, the feed runs flat out and measures a full queue) |
| `--lobster file.csv` | Use real LOBSTER data; the price window is sized from the file |
| `--price-divisor D` | Rescale LOBSTER prices |
| `--no-huge-pages` | Use normal 4 KB pages for the order pool |
| `--force-fifo` | Force `SCHED_FIFO` even when RT throttling is on |
| `--multiprocess` | Also run the two-process shared-memory version (build with `-DLB_USE_MULTIPROCESS=ON`) |

<details>
<summary><b>All CMake options</b></summary>

| Option | Default | Meaning |
|---|---|---|
| `LB_BUILD_TESTS` | ON | Build the GoogleTest suite |
| `LB_BUILD_BENCHMARKS` | ON | Build the benchmarks |
| `LB_USE_MULTIPROCESS` | OFF | Build the `fork()` + shared-memory variant |
| `LB_USE_HUGEPAGES` | ON | Try `MAP_HUGETLB` (falls back automatically) |
| `LB_WARNINGS_AS_ERRORS` | ON | Treat warnings as errors |
| `LB_ENABLE_TSAN` / `LB_ENABLE_ASAN` | OFF | ThreadSanitizer / AddressSanitizer + UBSan |
| `LB_TRACK_ALLOCATIONS` | OFF | Count every heap allocation (used to prove the zero-allocation claim) |

</details>

---

## Trading signals

| Signal | Idea in one line | Source |
|---|---|---|
| **Order Flow Imbalance (OFI)** | More buying pressure than selling at the best prices tends to push the price up | Cont, Kukanov & Stoikov (2014) |
| **Book imbalance** | Compare total bid and ask size over 5 levels, giving nearer levels more weight | Standard microstructure measure |
| **Microprice momentum** | Track the size-weighted mid price (microprice) and how fast it moves | Classic microprice definition |

The backtest reports **hit rate** (how often the signal predicted direction correctly), **information coefficient** (correlation with future price moves) and a simple PnL.

> **Honest note:** the built-in simulator has no informed traders, so its "alpha" comes only from book mechanics. Use real LOBSTER data for results that mean something economically.

---

## Testing and quality

- **64 tests** (65 with allocation tracking) covering the order book, hash map, bitmap, ring buffer, signals, feed parsing, simulator, risk engine, exchange and latency histogram.
- **Stress tests:** 200,000 items through the lock-free ring across two threads, 3 million add/cancel cycles, and 50,000 random bitmap operations checked against a simple reference.
- **CI on every push:** GCC Release with warnings as errors, allocation tracking, ThreadSanitizer, ASan + UBSan, a LOBSTER smoke test, and the multiprocess variant.

## Engineering highlights

A code review found **13 real defects** that the first 40 tests missed. The most interesting:

| Problem | Effect | Fix |
|---|---|---|
| Hash-map tombstones never cleared | Add + cancel slowed from 47 ns to **50,000 ns** after a few million orders | Backward-shift deletion |
| Fixed price window | Real LOBSTER data was silently rejected, 182 of 182 adds | Window sized from the data, plus reject counters |
| Simulated exchange kept every order | 395 µs per trade after 100k orders | Track only working orders: **2 ns** |
| Linear scan for the next price level | 127 µs on a thin book | Two-level bitmap with `clz`/`ctz`: **52 ns** |
| `SCHED_FIFO` busy loop vs Linux RT throttling | 36 ms tail latency | Use FIFO only when throttling is off: **34 µs** |

Full list with before/after numbers: **[docs/FIXES.md](docs/FIXES.md)**.

---

## Project structure

```
include/          headers, one folder per component
  orderbook/      OrderBook, PoolAllocator, FixedHashMap, LevelBitmap
  feed/           message format, LOBSTER + binary parser, market simulator
  alpha/          OFI, book imbalance, microprice momentum
  concurrency/    lock-free SPSC ring, mutex baseline, CPU spin hint
  os/             core pinning, real-time scheduling, huge pages, NUMA info
  latency/        TSC clock, latency histogram
  oms/            risk engine, queue-aware simulated exchange
  backtest/       hit rate / IC / PnL harness
  multiprocess/   shared-memory channel
src/              implementations + main.cpp (the demo)
tests/            GoogleTest suite
benchmarks/       Google Benchmark + custom thread benchmarks
scripts/          benchmark runner and plotting scripts
data/             small LOBSTER-format sample
docs/             diagrams and FIXES.md
```

---

## Limitations and next steps

- Single instrument; a multi-symbol engine would need per-symbol books and combined risk.
- Offline data only; a live feed would need an ITCH or FIX decoder.
- Tail latency should be re-measured on isolated cores (`isolcpus`, RT throttling off).
- Possible next steps: kernel-bypass networking (DPDK), NUMA-local memory on multi-socket machines, a cross-process latency benchmark.

## References

- Cont, R., Kukanov, A., & Stoikov, S. (2014). *The Price Impact of Order Book Events*. Journal of Financial Econometrics.
- Cont, R., Stoikov, S., & Talreja, R. (2010). *A Stochastic Model for Order Book Dynamics*. Operations Research. (Basis of the simulator.)
- Huang, R., & Polak, T. (2011). *LOBSTER: Limit Order Book Reconstruction System*. [lobsterdata.com](https://lobsterdata.com)
- Drepper, U. (2007). *What Every Programmer Should Know About Memory*.
- `data/sample_ticks.csv` is generated by this project's own simulator; it is not third-party data.

## License

MIT. See [LICENSE](LICENSE).
