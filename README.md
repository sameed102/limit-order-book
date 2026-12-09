# limit-order-book

A deterministic, single-threaded limit order book matching engine in C++17, with tests, benchmarks and a stochastic order-flow simulator.

## Semantics

- Prices are integer ticks and quantities are integers; no floating point in the engine.
- Matching is price-time priority. The trade price is the resting order's price.
- Market orders never rest: any unfilled remainder is cancelled.
- Modify: reducing quantity keeps queue priority; changing price or increasing quantity cancels and re-enters (loses priority).
- Order types: limit, market, IOC, FOK, post-only.
- The engine is deterministic: an input event stream produces an output event stream (accepted, trade, cancel, modify, reject). All randomness is seeded.
- **Non-goals:** self-trade prevention is out of scope; concurrency is out of scope (single-threaded by design).

## Build and run

Requires CMake >= 3.16 and a C++17 compiler (GCC or Clang) on Linux or macOS.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/lob_demo
```

The build uses `-Wall -Wextra -Werror` on this project's own targets.

## Design

### API

```cpp
lob::OrderBook book;
std::vector<lob::Event> out;                       // output event stream
book.submit({id, Side::Buy, OrderType::Limit, price, qty}, out);
book.cancel(id, out);
book.modify(id, new_price, new_qty, out);          // new_qty = new open quantity
```

Each call appends events in the order they happened: `Accepted`, then `Trade`s, then at most one `Cancel` for an unfilled IOC/FOK/market remainder. A limit remainder rests silently. Invalid input, or a post-only order that would cross, produces a single `Reject` and no other event.

### Data structures

| Piece | Structure | Why | Cost |
|---|---|---|---|
| Price levels, per side | `std::map<Price, Level>` (descending comparator for bids, so `begin()` is always the best price) | Levels must be iterated in price order to sweep the book; ordered map gives that with simple code | best price O(1), insert/erase level O(log L), L = non-empty levels |
| Queue at a level | `std::list<Order>` | FIFO for time priority; erasing from the middle is O(1) and iterators stay valid | push back / pop front / erase by iterator O(1) |
| Order lookup | `unordered_map<OrderId, Locator{side, price, list iterator}>` | A cancel needs to find the order without scanning | cancel O(1) average (+ O(log L) only if its level empties) |
| Level total | cached `Qty` in each level | Depth queries and FOK checks do not walk queues | O(1) |

A matching sweep costs O(F + K log L) for F fills and K levels exhausted.

### Rules as implemented

- Trade price is the resting order's price; the trade event carries the aggressor id and the resting id.
- **Limit**: matches while the best opposite price satisfies the limit, then rests the remainder at the back of its level's queue.
- **Market**: no price; takes whatever is available, cancels the rest (`Accepted`, trades, `Cancel`). A market order on an empty side produces `Accepted` then a full `Cancel`.
- **IOC**: a limit order whose remainder is cancelled instead of resting.
- **FOK**: first checks the available crossing liquidity (stops as soon as the quantity is covered). If it is insufficient, nothing trades and the order is cancelled whole.
- **Post-only**: rejected if its price would cross the best opposite price; otherwise it rests like a limit.
- **Modify**: same price and quantity not larger keeps its queue position (`priority_kept = true`). Anything else cancels and re-enters as a plain limit order at the back of the queue, and may match immediately if the new price crosses. Re-entry emits `Modify` followed by any trades.
- **Ids** must be unique among live orders. Reusing an id after the order has filled or been cancelled is allowed.
- Validation: quantity must be positive, limit prices must be positive.

## Testing

```bash
cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure
# with AddressSanitizer + UBSan:
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DLOB_SANITIZE=ON && cmake --build build-asan && ctest --test-dir build-asan
```

GoogleTest is fetched with CMake `FetchContent` on first configure (needs network once).

| Suite | What it checks |
|---|---|
| `tests/test_order_book.cpp` | 40 hand-written cases, each asserting the exact event stream: empty book, market order on an empty side, partial and multi-level fills, crossing orders, same-price time priority, cancels at a shared price, every modify case, IOC, FOK, post-only, validation and id reuse |
| `tests/test_differential.cpp` | 40 seeds x 20,000 random operations run through the engine and `tests/reference_book.h`, a deliberately naive sorted-vector book that shares no code with the engine. Every output event, the best prices, per-side volume and order count must match after every operation. Also checks that one seed always yields the same event stream |
| `tests/test_id_table.cpp` | The flat id table against `std::unordered_map` under random churn (dense, sparse and growing id ranges), plus sequential ids and a full drain |
| `tests/test_invariants.cpp` | 20 seeds x 20,000 operations. A shadow model of the resting orders is rebuilt from the engine's own events and compared with the engine after every step: quantities are conserved, trades happen at the resting price and never through the aggressor's limit, fills come in price order, FOK never partially fills, the book is never crossed, best bid < best ask |

The random flow (`tests/flow.h`) uses a narrow price band, so crossings, sweeps, rejects, duplicate ids and unknown ids are all frequent. It uses raw `mt19937_64` output rather than `<random>` distributions, so a seed gives the same flow on every standard library.

CI (`.github/workflows/ci.yml`) builds and tests with GCC and Clang in Release, and runs a separate ASan + UBSan job, on every push and pull request.

## Benchmarks

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
./build/bench/lob_bench                  # both engines, 2M orders, 7 reps
./build/bench/lob_bench --reps 15 --seed 42 --engine current
```

`lob_bench` replays the same pre-generated order flow through the **baseline** (a frozen copy of the Stage 1/2 engine in `bench/baseline/`, also tagged `baseline-v1`) and the **current** engine, interleaving them on every repetition so drift and thermal state hit both equally. Before timing it checks that both engines emit byte-identical events for every order.

### Methodology

- Release build (`-O3 -DNDEBUG`), single thread, fixed seed (42), no other work during the run.
- 2,000,000 orders: the first 200,000 are replayed untimed to reach a steady book, the other 1,800,000 are measured. One full unmeasured pass per engine warms code, caches and the allocator before any repetition counts.
- Throughput: a single clock read around the whole measured region, per repetition. Reported value is the **median of 15 repetitions** (min and max shown).
- Latency: a separate pass with a clock read around each order, so timer cost never pollutes the throughput figure. Percentiles are pooled over all repetitions (27M samples per engine).
- The order flow (`bench/realistic_flow.h`) is generated by running a seeded model through a scratch book, so cancels and modifies always target orders that are really resting: passive limits at a geometric distance from mid (most within 1-4 ticks, tail out to 60), 34% cancels, 4% modifies, about 3% marketable limits, 1% market, 1% IOC, the rest post-only. About 1,700 orders are resting at the end; there are 0.25 trades per order.

### Results

Apple M3 (8 cores, 16 GB), Apple clang 21.0.0, macOS, `-O3 -DNDEBUG`. Raw output: [docs/benchmark-results.txt](docs/benchmark-results.txt).

| | Baseline | Current | |
|---|---|---|---|
| Throughput (median of 15) | 18.6 M orders/s | **44.1 M orders/s** | **2.37x** |
| Mean time per order | 54 ns | 23 ns | |
| Latency p50 | 42 ns | below timer resolution | |
| Latency p90 | 83 ns | 42 ns | |
| Latency p99 | 125 ns | 83 ns | |
| Latency p99.9 | 417 ns | 166 ns | |

| Step | Change | Throughput | vs baseline |
|---|---|---|---|
| 0 | Baseline: `std::map` + `std::list` + `std::unordered_map` | 18.6 M/s | 1.00x |
| 1 | Pooled intrusive order list (contiguous pool, index links, level back-pointer) | 26.5 M/s | 1.42x |
| 2 | Flat open-addressing id table in place of `std::unordered_map` | 44.1 M/s | 2.37x |

**Read the latency rows with care.** Apple silicon's timer ticks at 24 MHz, so every latency sample is quantised to multiples of about 42 ns, and a back-to-back pair of clock reads costs 0-42 ns. At 23 ns per order the median is simply below what this clock can resolve. The throughput number (one clock read for 1.8M orders) is the reliable comparison; the tail percentiles are indicative. A Linux x86 machine with a TSC clock would resolve single-digit nanoseconds. The step-1 row was measured once during development and is not separately reproducible from a tag; the baseline and final rows are.

### Profiles that motivated each change

Profiled with the macOS `sample` tool at 1 ms intervals on a `-g -fno-omit-frame-pointer` Release build, with the latency timer disabled (`--latency 0`). Full reports are in [docs/profiles/](docs/profiles/); [summarize.py](docs/profiles/summarize.py) produces the table below from them. On Linux the equivalent is `perf record -g ./lob_bench --latency 0 --engine current` followed by `perf report` or a flamegraph.

| Share of samples | Baseline | After step 1 | After step 2 |
|---|---|---|---|
| `malloc` / `free` / `new` / `delete` | **38.2%** | 25.8% | 0.5% |
| `std::unordered_map` code | 2.8% | 4.1% | - |
| `std::map` rebalancing | 0.3% | 0.3% | 0.4% |
| Engine code (incl. inlined) | 56.4% | 67.2% | 96.2% |

1. **Baseline profile:** 38% of the time was in the allocator, from two heap allocations per resting order (a `std::list` node and an `unordered_map` node), plus a `std::map::find` on every cancel (`erase_resting` was the single hottest function at 15.5%). Hashing and tree rebalancing together were only about 3%, so the cost was *allocation and pointer chasing*, not the algorithms.
2. **Step 1** moved orders into one contiguous pool linked by 32-bit indices, with a free list. Each node stores a pointer to its level (safe because `std::map` nodes never move), so a cancel needs no price lookup. `erase_resting` fell from 1018 to 168 samples.
3. **Step 2:** after step 1 the allocator was still 26%, and almost all of it was the `unordered_map` node per order. The flat table is one array of 16-byte slots with linear probing and backward-shift deletion (no tombstones), at most half full.

### What is left

The hottest function is now `rest` (about 28% of samples), which is dominated by the `std::map` insert/lookup of the price level. The next step would be a contiguous price ladder indexed by tick around the touch (see DESIGN.md); it is not done here because it needs a bounded price window and the profile says the remaining cost is spread across the engine rather than concentrated.

## Simulation

_TODO (Stage 4)_
