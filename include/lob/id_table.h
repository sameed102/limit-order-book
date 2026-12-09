#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "lob/types.h"

namespace lob {

// Open-addressing hash table from order id to pool handle: one contiguous array, linear probing,
// backward-shift deletion (no tombstones), kept at most half full. Unlike std::unordered_map it never
// allocates per entry, and a lookup is usually a single cache line. Accepts arbitrary 64-bit ids.
class IdTable {
public:
    using Handle = std::uint32_t;
    static constexpr Handle kNone = ~Handle{0};

    IdTable() { reset(kInitialBits); }

    Handle find(OrderId id) const {
        for (std::size_t i = home(id);; i = (i + 1) & mask_) {
            const Slot& s = slots_[i];
            if (s.val == kNone) return kNone;
            if (s.key == id) return s.val;
        }
    }

    // `id` must not already be present.
    void insert(OrderId id, Handle h) {
        if ((size_ + 1) * 2 > slots_.size()) grow();
        place(id, h);
        ++size_;
    }

    // Returns true if the id was present.
    bool erase(OrderId id) {
        std::size_t i = home(id);
        while (true) {
            if (slots_[i].val == kNone) return false;
            if (slots_[i].key == id) break;
            i = (i + 1) & mask_;
        }
        // Backward shift: pull later entries of the probe run into the hole unless that would move
        // them before their home slot.
        for (std::size_t j = (i + 1) & mask_; slots_[j].val != kNone; j = (j + 1) & mask_) {
            if (((j - home(slots_[j].key)) & mask_) >= ((j - i) & mask_)) {
                slots_[i] = slots_[j];
                i = j;
            }
        }
        slots_[i].val = kNone;
        --size_;
        return true;
    }

    std::size_t size() const { return size_; }

private:
    struct Slot {
        OrderId key;
        Handle val;  // kNone marks an empty slot
    };
    static constexpr unsigned kInitialBits = 12;

    // Fibonacci hashing: the top bits of key * 2^64/phi spread even sequential ids evenly.
    std::size_t home(OrderId id) const { return static_cast<std::size_t>((id * 0x9E3779B97F4A7C15ull) >> shift_); }

    void reset(unsigned bits) {
        slots_.assign(std::size_t{1} << bits, Slot{0, kNone});
        mask_ = slots_.size() - 1;
        shift_ = 64 - bits;
    }
    void place(OrderId id, Handle h) {
        std::size_t i = home(id);
        while (slots_[i].val != kNone) i = (i + 1) & mask_;
        slots_[i] = {id, h};
    }
    void grow() {
        std::vector<Slot> old = std::move(slots_);
        reset(64 - shift_ + 1);
        for (const Slot& s : old) {
            if (s.val != kNone) place(s.key, s.val);
        }
    }

    std::vector<Slot> slots_;
    std::size_t mask_ = 0;
    unsigned shift_ = 0;
    std::size_t size_ = 0;
};

}  // namespace lob
