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
| `tests/test_invariants.cpp` | 20 seeds x 20,000 operations. A shadow model of the resting orders is rebuilt from the engine's own events and compared with the engine after every step: quantities are conserved, trades happen at the resting price and never through the aggressor's limit, fills come in price order, FOK never partially fills, the book is never crossed, best bid < best ask |

The random flow (`tests/flow.h`) uses a narrow price band, so crossings, sweeps, rejects, duplicate ids and unknown ids are all frequent. It uses raw `mt19937_64` output rather than `<random>` distributions, so a seed gives the same flow on every standard library.

CI (`.github/workflows/ci.yml`) builds and tests with GCC and Clang in Release, and runs a separate ASan + UBSan job, on every push and pull request.

## Benchmarks

_TODO (Stage 3)_

## Simulation

_TODO (Stage 4)_
