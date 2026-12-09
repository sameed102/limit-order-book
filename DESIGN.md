# Design notes

## Decision log

| # | Stage | Decision | Reason |
|---|---|---|---|
| 1 | 1 | Integer `int64` ticks and lots | No rounding error, exact equality, deterministic across machines |
| 2 | 1 | Engine appends to a caller-supplied `std::vector<Event>` | Output is a plain, replayable event stream; the caller can reuse the buffer so there is no per-call allocation in steady state |
| 3 | 1 | One flat `Event` struct instead of `std::variant` | Trivially comparable (`==`), easy to diff in tests and write to a log |
| 4 | 1 | `std::map` per side, `std::list` per level, `unordered_map` id index | Simplest correct baseline with the right big-O; Stage 3 replaces them based on profiles |
| 5 | 1 | Cached total quantity per level | O(1) depth and FOK checks |
| 6 | 1 | Market/IOC/FOK remainders: `Accepted` then `Cancel`; post-only crossing: `Reject` | Accepted means the order passed validation; a post-only order that cannot rest never entered the book |
| 7 | 1 | Modify re-entry is a plain limit order, and its new quantity is the new open quantity | One rule, no hidden filled-quantity state |
| 8 | 1 | Aggressor limit for market orders is `INT64_MAX`/`INT64_MIN` | Market orders reuse the limit matching loop with no special case |
| 9 | 2 | Differential oracle is a sorted vector per side with linear scans, written independently of the engine | If the oracle shared the engine's structures, a shared misunderstanding would pass; O(n) is irrelevant at test sizes |
| 10 | 2 | Compare the full event stream, not just final state | Catches ordering bugs (e.g. wrong queue position) that a final-book comparison can miss |
| 11 | 2 | Invariant test builds its model from engine output events only | Checks that the event stream is a complete and truthful description of the book, which is what downstream consumers rely on |
| 12 | 2 | Generator draws from raw `mt19937_64`, not `std::*_distribution` | Distributions are implementation-defined, so the same seed would give different flow on libstdc++ and libc++ |
| 13 | 2 | `-Werror` on our targets only; sanitizers via a CMake option, in their own CI job | Third-party warnings can't break the build; sanitizer runs are ~40x slower so they get a separate Debug job |
| 14 | 2 | GoogleTest via `FetchContent` with a pinned tag | No system dependency, reproducible version |
| 15 | 3 | Baseline kept two ways: git tag `baseline-v1` and a frozen copy in `bench/baseline/` | The copy lets one binary A/B both engines in the same run, interleaved; the tag guarantees the original is recoverable |
| 16 | 3 | Optimize only what the profile showed: allocation, not algorithms | Baseline spent 38% in malloc/free and about 3% in hashing and tree rebalancing, so a "faster data structure" would have optimized the wrong thing |
| 17 | 3 | Orders in a contiguous pool, linked by `uint32` handles, with a free list | No allocation per order; 48-byte nodes sit near each other; handles are half the size of pointers and survive pool growth |
| 18 | 3 | Each node stores a `Level*` into the `std::map` | Map nodes are address-stable, so cancel skips the O(log L) price lookup. Safe only because a level is erased exactly when its last order leaves |
| 19 | 3 | Open-addressing id table (linear probing, Fibonacci hash, backward-shift delete, load <= 0.5) instead of a direct id-indexed array | A direct array is faster still but needs small dense ids and would let one huge id exhaust memory. The hash table takes any 64-bit id |
| 20 | 3 | Kept `std::map` for price levels | After steps 1 and 2 it is only 0.4% of samples for rebalancing; a ladder needs a bounded price window, which changes what inputs the engine accepts |
| 21 | 3 | Benchmark flow generated through a scratch book, with a depth controller | First attempt let the book drain to 3 resting orders, which made both engines look trivially fast. Cancels now hit live orders and depth stays around a thousand or two |
| 22 | 4 | Gillespie (exact continuous-time) simulation of independent Poisson clocks | No discretization error, and per-level arrival rates map directly onto the CST model |
| 23 | 4 | Arrival rate `k / d^alpha` by distance from mid, non-crossing limit orders only | Matches the brief; keeps every trade attributable to a market order |
| 24 | 4 | Report both aggregate and per-window metrics, plus depth-by-distance and impact-by-size | Windows show behaviour over time; the two profile tables check the model structure against theory |
| 25 | 4 | Plots are committed under `docs/sim/`; CSV output stays git-ignored | The README needs images; the CSVs are cheap to regenerate and byte-reproducible |
| 26 | 4 | State volatility clustering as a *partial* failure with numbers, not "absent" | Measured lag-1 autocorrelation of absolute returns is 0.09-0.15, so a flat claim of no clustering would be false; it is short-lived, not absent |

## Simulation notes (Stage 4)

- **Why an event-driven simulation:** the CST model is defined in continuous time with independent Poisson clocks. Gillespie's algorithm is exact (no time-step bias) and needs only the total rate and a proportional pick. Cost per event is O(depth) to build the per-level rates (about 2M events/s here); a rate tree (Fenwick) would make it O(log depth) if that ever mattered.
- **The engine is the system under test:** the simulator submits real orders and observes real events, so any engine bug would show up as a broken invariant. Its own bookkeeping (the live-order list used to pick cancel victims) is cross-checked against the engine every step in `tests/test_sim.cpp`.
- **Distance is measured from mid, not from the opposite best**, as the task specified; the CST paper uses the opposite best quote. Both give arrivals concentrated near the touch.
- **Limit orders never cross** by construction, so every limit order rests in full and every trade is caused by a market order. This keeps the order-to-trade and fill-rate metrics easy to interpret, and it means post-only and IOC/FOK are not exercised by this flow (the unit and differential tests cover them).
- **Price impact is the immediate mid move per market order,** the simplest measure that varies over time. It is not a permanent-impact estimate.
- **Honest limits** of the volatility analysis: the lag-1 autocorrelation of absolute returns was checked on three seeds and two window sizes, not a systematic study.

## Testing strategy (Stage 2)

- **Unit tests** pin down the exact semantics, one behaviour per test, with the full event stream asserted.
- **Differential testing** answers "does the fast structure behave like the obviously-correct slow one?" over hundreds of thousands of random operations, including invalid ids, quantities and prices.
- **Invariants** answer "is the output self-consistent?" without needing an oracle, so they would still work if the reference book had a bug of its own.
- **Sanitizers** catch memory and UB bugs the logic tests cannot see. In practice UBSan caught a divide-by-zero in the test generator itself (first operation was a cancel with no ids issued yet). It was silent on ARM and would have crashed on x86 CI.
- **Mutation check** (done by hand): changing the fill size in a copy of the engine made 21 tests fail, including the differential test.
- **Not covered:** concurrency (a non-goal), very large books, extreme integer values (overflow near `INT64_MAX` is not handled; the engine assumes sane tick and lot ranges).

## Complexity table

| Operation | Cost | Note |
|---|---|---|
| Best bid / ask | O(1) | `begin()` of the ordered map |
| Submit, no match, new level | O(log L) | map insert |
| Submit, no match, existing level | O(log L) | map lookup, then O(1) list push |
| Match | O(F + K log L) | F fills, K levels emptied |
| Cancel | O(1) expected (+ O(log L) only if the level empties) | flat-table probe, unlink by index, level reached through a stored pointer |
| Modify, reduce size | O(1) expected | in place, through the node's level pointer |
| Modify, otherwise | cancel + submit | |
| FOK pre-check | O(K) | walks only the crossing levels, stops at the quantity |
| `volume()` | O(L) | query for tests, not on the hot path |

## Stage 3: performance notes

- **Memory:** the node pool grows to the peak number of simultaneously live orders and never shrinks (freed slots are reused). The id table doubles at half load and never shrinks.
- **Growth spikes:** a pool or table growth is a single O(n) copy on the order that triggers it, which shows up in the max latency. A production engine would reserve capacity up front.
- **Invariant the level pointer depends on:** `Node::level` stays valid because a `Level` is erased only when its queue becomes empty, i.e. when no node can point to it. `erase_resting` and `match` are the only places that erase levels.
- **Determinism is unchanged:** the optimized engine emits byte-identical events (checked at the start of every benchmark run and by the full differential and invariant suites), and the new `IdTable` is tested against `std::unordered_map` under random churn.
- **Timer limits:** on Apple silicon the clock resolves about 42 ns, so sub-50 ns latencies cannot be measured per order; throughput is the trustworthy figure there.

## Alternatives considered

- **Sorted `std::vector` of levels**: good cache behaviour and the best price sits at the back, but mid-vector insertion is O(L). This is the shape of the naive reference book in Stage 2.
- **Flat price ladder** (array indexed by tick): O(1) level access, no allocation; needs a bounded price range and a best-price pointer scan. Not done in Stage 3 (see decision 20); it is the next optimization, since `rest` is now the hottest function.
- **`std::deque` per level**: better locality, but cancel from the middle is O(n). Done instead: an intrusive list over a pool (Stage 3).
- **Direct id-indexed array**: O(1) lookup with no hashing, but needs dense small ids (decision 19).
- **Lazy cancellation** (mark dead, skip when matching): cheaper cancel, but the book is no longer exactly its visible state, which complicates invariant checks.
- **Callback or listener for output**: no buffer, but events cannot be inspected or compared as a value.

## What I'd change at scale

- Replace the remaining `std::map` with a contiguous ladder around the touch (the pooled queues and flat id table are already done), and reserve pool and table capacity at startup.
- Calibrate the simulator (k, alpha, theta, mu) to real limit-order-book data, and add order-sign persistence and Hawkes-style clustering if realism of the flow matters.
- Pin the thread and use a cycle-accurate clock (TSC) to measure sub-50 ns latencies; measure on x86 Linux with `perf`.
- Sequence numbers and a timestamp on every event, with an append-only journal for replay and recovery.
- Shard by instrument; keep one writer thread per book rather than locking.
- Risk and self-trade checks upstream of the matcher; tick-size and lot-size validation.
- A binary wire format for events and zero-allocation output buffers.
