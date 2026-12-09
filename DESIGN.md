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
| Cancel | O(1) avg (+ O(log L) if the level empties) | hash lookup, list erase by iterator |
| Modify, reduce size | O(1) avg + O(log L) level lookup | in place |
| Modify, otherwise | cancel + submit | |
| FOK pre-check | O(K) | walks only the crossing levels, stops at the quantity |
| `volume()` | O(L) | query for tests, not on the hot path |

## Alternatives considered

- **Sorted `std::vector` of levels**: good cache behaviour and the best price sits at the back, but mid-vector insertion is O(L). This is the shape of the naive reference book in Stage 2.
- **Flat price ladder** (array indexed by tick): O(1) level access, no allocation; needs a bounded price range and a best-price pointer scan. Stage 3 candidate.
- **`std::deque` or intrusive list per level**: better locality; cancel from the middle of a deque is O(n). An intrusive list with pooled nodes is a Stage 3 candidate.
- **Storing orders by value in an id-indexed array**: O(1) lookup with no hashing. Stage 3 candidate.
- **Lazy cancellation** (mark dead, skip when matching): cheaper cancel, but the book is no longer exactly its visible state, which complicates invariant checks.
- **Callback or listener for output**: no buffer, but events cannot be inspected or compared as a value.

## What I'd change at scale

- Replace `map` and `list` with a pooled, cache-friendly layout (contiguous ladder around the touch, intrusive queues, id-indexed order table).
- Sequence numbers and a timestamp on every event, with an append-only journal for replay and recovery.
- Shard by instrument; keep one writer thread per book rather than locking.
- Risk and self-trade checks upstream of the matcher; tick-size and lot-size validation.
- A binary wire format for events and zero-allocation output buffers.
