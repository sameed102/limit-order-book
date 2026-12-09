#pragma once

// Benchmark order flow: mostly passive limit orders near the touch (geometric distance from mid,
// with a thin far tail), ~40% cancels of orders that are really still resting, a few modifies,
// and a small share of marketable orders that actually trade. Generated once from a seed by running
// the flow through a throwaway book so that cancels and modifies target live orders.

#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

#include "baseline/order_book.h"
#include "flow.h"  // tests/flow.h: Op and apply()

namespace lob::bench {

using lob::test::Op;

struct FlowStats {
    std::size_t ops = 0, submits = 0, cancels = 0, modifies = 0, trades = 0, cancel_hits = 0;
    std::size_t resting_at_end = 0;
};

class RealisticFlow {
public:
    explicit RealisticFlow(std::uint64_t seed) : rng_(seed) {}

    std::vector<Op> generate(std::size_t n, FlowStats& stats) {
        std::vector<Op> ops;
        ops.reserve(n);
        std::vector<Event> ev;
        while (ops.size() < n) {
            Op op = next();
            ev.clear();
            lob::test::apply(book_, op, ev);
            observe(op, ev, stats);
            ops.push_back(op);
        }
        stats.ops = ops.size();
        stats.resting_at_end = book_.order_count();
        return ops;
    }

private:
    struct Live {
        OrderId id;
        Side side;
        Price price;
        Qty qty;
    };

    std::uint64_t below(std::uint64_t n) { return rng_() % n; }

    Qty qty() { return below(20) == 0 ? 20 + static_cast<Qty>(below(80)) : 1 + static_cast<Qty>(below(10)); }

    // Distance from mid in ticks: geometric (mean ~2.3), capped, so most orders sit at the touch.
    Price offset() {
        Price d = 0;
        while (d < 60 && below(100) < 70) ++d;
        return d;
    }

    Op passive(Side side, OrderType type = OrderType::Limit) {
        const Price d = 1 + offset();
        const Price px = side == Side::Buy ? mid_ - d : mid_ + d;
        return Op{Op::Kind::Submit, {++next_id_, side, type, px, qty()}, 0, 0, 0};
    }

    Op next() {
        if (below(100) == 0) mid_ += below(2) ? 1 : -1;  // slow drift of the reference price
        const Side side = below(2) ? Side::Buy : Side::Sell;
        const auto roll = below(100);

        // Depth controller: above the target the mix tilts toward cancels, below it toward adds, so the
        // book hovers around kTargetResting orders instead of draining or growing without bound.
        const bool deep = live_.size() > kTargetResting;
        const std::uint64_t add_cut = deep ? 40 : 52;
        const std::uint64_t cancel_cut = 86;
        if (roll < add_cut || (live_.empty() && roll < 90)) return passive(side);

        if (roll < cancel_cut) {  // cancel a live order
            const Live& l = live_[below(live_.size())];
            return Op{Op::Kind::Cancel, {}, l.id, 0, 0};
        }
        if (roll < 90) {  // modify a live order: half shrink in place, half move one tick
            const Live& l = live_[below(live_.size())];
            if (below(2)) return Op{Op::Kind::Modify, {}, l.id, l.price, l.qty > 1 ? l.qty - 1 : 1};
            return Op{Op::Kind::Modify, {}, l.id, l.price + (below(2) ? 1 : -1), l.qty};
        }
        if (roll < 93) {  // marketable limit that reaches 0-2 ticks into the opposite side
            const auto best = side == Side::Buy ? book_.best_ask() : book_.best_bid();
            const Price base = best ? *best : mid_;
            const Price slip = static_cast<Price>(below(3));
            const Price px = side == Side::Buy ? base + slip : base - slip;
            return Op{Op::Kind::Submit, {++next_id_, side, OrderType::Limit, px > 0 ? px : 1, qty()}, 0, 0, 0};
        }
        if (roll < 94) return Op{Op::Kind::Submit, {++next_id_, side, OrderType::Market, 0, qty()}, 0, 0, 0};
        if (roll < 95) {
            const auto best = side == Side::Buy ? book_.best_ask() : book_.best_bid();
            const Price px = best ? *best : mid_;
            return Op{Op::Kind::Submit, {++next_id_, side, OrderType::IOC, px, qty()}, 0, 0, 0};
        }
        return passive(side, OrderType::PostOnly);
    }

    static Qty filled_qty(const std::vector<Event>& ev) {
        Qty filled = 0;
        for (const Event& e : ev) {
            if (e.type == EventType::Trade) filled += e.qty;
        }
        return filled;
    }

    // Keep the list of live ids in step with what the book actually did.
    void observe(const Op& op, const std::vector<Event>& ev, FlowStats& st) {
        for (const Event& e : ev) {
            if (e.type == EventType::Trade) {
                ++st.trades;
                reduce(e.resting_id, e.qty);
            }
        }
        switch (op.kind) {
            case Op::Kind::Submit: {
                ++st.submits;
                const bool can_rest = op.order.type == OrderType::Limit || op.order.type == OrderType::PostOnly;
                if (can_rest && !ev.empty() && ev[0].type == EventType::Accepted) {
                    const Qty left = op.order.qty - filled_qty(ev);
                    if (left > 0) add({op.order.id, op.order.side, op.order.price, left});
                }
                break;
            }
            case Op::Kind::Cancel:
                ++st.cancels;
                if (!ev.empty() && ev[0].type == EventType::Cancel) {
                    ++st.cancel_hits;
                    remove(op.id);
                }
                break;
            case Op::Kind::Modify:
                ++st.modifies;
                if (!ev.empty() && ev[0].type == EventType::Modify) {
                    remove(op.id);
                    const Qty left = ev[0].qty - filled_qty(ev);
                    if (left > 0) add({op.id, ev[0].side, ev[0].price, left});
                }
                break;
        }
    }

    void add(const Live& l) {
        pos_[l.id] = live_.size();
        live_.push_back(l);
    }
    void remove(OrderId id) {
        const auto it = pos_.find(id);
        if (it == pos_.end()) return;
        const std::size_t i = it->second;
        pos_.erase(it);
        if (i + 1 != live_.size()) {
            live_[i] = live_.back();
            pos_[live_[i].id] = i;
        }
        live_.pop_back();
    }
    void reduce(OrderId id, Qty q) {
        const auto it = pos_.find(id);
        if (it == pos_.end()) return;
        live_[it->second].qty -= q;
        if (live_[it->second].qty <= 0) remove(id);
    }

    std::mt19937_64 rng_;
    lob::baseline::OrderBook book_;
    std::vector<Live> live_;
    std::unordered_map<OrderId, std::size_t> pos_;
    static constexpr std::size_t kTargetResting = 4000;
    OrderId next_id_ = 0;
    Price mid_ = 10000;
};

}  // namespace lob::bench
