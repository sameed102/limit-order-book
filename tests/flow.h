#pragma once

#include <cstdint>
#include <random>
#include <vector>

#include "lob/types.h"

namespace lob::test {

struct Op {
    enum class Kind { Submit, Cancel, Modify } kind;
    NewOrder order;  // Submit
    OrderId id;      // Cancel / Modify target
    Price price;     // Modify
    Qty qty;         // Modify
};

// Seeded random order flow in a narrow price band so crossings, sweeps and rejects are all frequent.
// Uses raw mt19937_64 output (not <random> distributions) so a seed means the same flow everywhere.
class FlowGen {
public:
    explicit FlowGen(std::uint64_t seed) : rng_(seed) {}

    Op next() {
        const auto roll = below(100);
        if (roll < 62) return submit();
        if (roll < 82) return Op{Op::Kind::Cancel, {}, target(), 0, 0};
        return Op{Op::Kind::Modify, {}, target(), price(), qty()};
    }

private:
    std::uint64_t below(std::uint64_t n) { return rng_() % n; }
    Price price() {
        if (below(100) == 0) return below(2) ? 0 : -3;  // invalid price
        return 90 + static_cast<Price>(below(21));      // 90..110
    }
    Qty qty() {
        if (below(100) == 0) return 0;  // invalid quantity
        return 1 + static_cast<Qty>(below(20));
    }
    OrderId target() {
        if (below(30) == 0) return next_id_ + 1000;  // never-seen id
        return 1 + below(next_id_ ? next_id_ : 1);   // a past id: live or already gone
    }

    Op submit() {
        OrderId id = ++next_id_;
        if (next_id_ > 1 && below(50) == 0) id = 1 + below(next_id_ - 1);  // possible duplicate id
        const Side side = below(2) ? Side::Buy : Side::Sell;
        const auto t = below(100);
        OrderType type = OrderType::Limit;
        if (t >= 60 && t < 70) type = OrderType::Market;
        else if (t >= 70 && t < 82) type = OrderType::IOC;
        else if (t >= 82 && t < 90) type = OrderType::FOK;
        else if (t >= 90) type = OrderType::PostOnly;
        const Price px = type == OrderType::Market ? 0 : price();
        return Op{Op::Kind::Submit, {id, side, type, px, qty()}, 0, 0, 0};
    }

    std::mt19937_64 rng_;
    OrderId next_id_ = 0;
};

template <class Book>
void apply(Book& book, const Op& op, std::vector<Event>& out) {
    switch (op.kind) {
        case Op::Kind::Submit: book.submit(op.order, out); break;
        case Op::Kind::Cancel: book.cancel(op.id, out); break;
        case Op::Kind::Modify: book.modify(op.id, op.price, op.qty, out); break;
    }
}

}  // namespace lob::test
