// Invariant checks on random flow. A shadow model of the resting orders is rebuilt purely from the
// engine's own output events, then compared with the engine's visible state after every operation.
#include <gtest/gtest.h>

#include <map>
#include <vector>

#include "flow.h"
#include "lob/order_book.h"

using namespace lob;
using namespace lob::test;

namespace {

struct Resting {
    Side side;
    Price price;
    Qty qty;
};

class Shadow {
public:
    // Applies one operation's events, recording a gtest failure on any violation.
    void apply(const Op& op, const std::vector<Event>& ev) {
        switch (op.kind) {
            case Op::Kind::Submit: on_submit(op.order, ev); break;
            case Op::Kind::Cancel: on_cancel(op.id, ev); break;
            case Op::Kind::Modify: on_modify(op, ev); break;
        }
    }

    const std::map<OrderId, Resting>& live() const { return live_; }

private:
    // Walks trades / remainder cancel for an aggressor that has already been accepted.
    // `events` starts at the first Trade (or the Cancel, or the end).
    void run_aggressor(OrderId id, Side side, OrderType type, Price limit, Qty qty,
                       std::vector<Event>::const_iterator it, std::vector<Event>::const_iterator end) {
        Price last_px = 0;
        bool any_trade = false;
        for (; it != end && it->type == EventType::Trade; ++it) {
            ASSERT_EQ(it->id, id);
            ASSERT_EQ(it->side, side);
            auto r = live_.find(it->resting_id);
            ASSERT_NE(r, live_.end()) << "trade against unknown resting order";
            ASSERT_NE(r->second.side, side) << "trade against own side";
            ASSERT_EQ(it->price, r->second.price) << "trade must be at the resting price";
            ASSERT_GT(it->qty, 0);
            ASSERT_LE(it->qty, r->second.qty);
            ASSERT_LE(it->qty, qty);
            if (type != OrderType::Market) {
                if (side == Side::Buy) {
                    ASSERT_LE(it->price, limit);
                } else {
                    ASSERT_GE(it->price, limit);
                }
            }
            if (any_trade) {  // price priority: never a worse price than the previous fill
                if (side == Side::Buy) {
                    ASSERT_GE(it->price, last_px);
                } else {
                    ASSERT_LE(it->price, last_px);
                }
            }
            any_trade = true;
            last_px = it->price;
            r->second.qty -= it->qty;
            if (r->second.qty == 0) live_.erase(r);
            qty -= it->qty;
        }
        if (it != end) {  // exactly one trailing Cancel for the remainder
            ASSERT_EQ(it->type, EventType::Cancel);
            ASSERT_EQ(it->id, id);
            ASSERT_EQ(it->qty, qty) << "cancelled quantity must equal the unfilled remainder";
            qty = 0;
            ASSERT_EQ(++it, end);
            ASSERT_NE(type, OrderType::Limit);
            ASSERT_NE(type, OrderType::PostOnly);
            if (type == OrderType::FOK) {
                ASSERT_FALSE(any_trade) << "FOK must not partially fill";
            }
        }
        if (qty > 0) {
            ASSERT_TRUE(type == OrderType::Limit || type == OrderType::PostOnly);
            live_[id] = {side, limit, qty};
        }
    }

    void on_submit(const NewOrder& o, const std::vector<Event>& ev) {
        ASSERT_FALSE(ev.empty());
        if (ev[0].type == EventType::Reject) {
            ASSERT_EQ(ev.size(), 1u);
            return;
        }
        ASSERT_EQ(ev[0].type, EventType::Accepted);
        ASSERT_EQ(live_.count(o.id), 0u);
        run_aggressor(o.id, o.side, o.type, o.price, o.qty, ev.begin() + 1, ev.end());
    }

    void on_cancel(OrderId id, const std::vector<Event>& ev) {
        ASSERT_EQ(ev.size(), 1u);
        const auto it = live_.find(id);
        if (it == live_.end()) {
            ASSERT_EQ(ev[0].type, EventType::Reject);
            return;
        }
        ASSERT_EQ(ev[0].type, EventType::Cancel);
        ASSERT_EQ(ev[0].qty, it->second.qty);
        live_.erase(it);
    }

    void on_modify(const Op& op, const std::vector<Event>& ev) {
        ASSERT_FALSE(ev.empty());
        const auto it = live_.find(op.id);
        if (it == live_.end() || op.qty <= 0 || op.price <= 0) {
            ASSERT_EQ(ev.size(), 1u);
            ASSERT_EQ(ev[0].type, EventType::Reject);
            return;
        }
        ASSERT_EQ(ev[0].type, EventType::Modify);
        const Side side = it->second.side;
        if (ev[0].priority_kept) {
            ASSERT_EQ(ev.size(), 1u);
            ASSERT_EQ(op.price, it->second.price);
            ASSERT_LE(op.qty, it->second.qty);
            it->second.qty = op.qty;
            return;
        }
        live_.erase(it);
        run_aggressor(op.id, side, OrderType::Limit, op.price, op.qty, ev.begin() + 1, ev.end());
    }

    std::map<OrderId, Resting> live_;
};

TEST(Invariants, RandomFlowKeepsBookConsistent) {
    for (std::uint64_t seed = 100; seed < 120; ++seed) {
        OrderBook book;
        Shadow shadow;
        FlowGen gen(seed);
        std::vector<Event> ev;

        for (int step = 0; step < 20000; ++step) {
            const Op op = gen.next();
            ev.clear();
            apply(book, op, ev);
            shadow.apply(op, ev);
            ASSERT_FALSE(::testing::Test::HasFailure()) << "seed " << seed << " step " << step;

            // Rebuild per-side / per-price quantities from the shadow and compare with the engine.
            Qty vol[2] = {0, 0};
            std::map<Price, Qty> depth[2];
            for (const auto& [id, r] : shadow.live()) {
                const int s = r.side == Side::Buy ? 0 : 1;
                vol[s] += r.qty;
                depth[s][r.price] += r.qty;
            }
            ASSERT_EQ(book.order_count(), shadow.live().size()) << "seed " << seed << " step " << step;
            ASSERT_EQ(book.volume(Side::Buy), vol[0]) << "quantity not conserved, seed " << seed << " step " << step;
            ASSERT_EQ(book.volume(Side::Sell), vol[1]) << "quantity not conserved, seed " << seed << " step " << step;
            for (Price p = 85; p <= 115; ++p) {
                ASSERT_EQ(book.depth_at(Side::Buy, p), depth[0].count(p) ? depth[0][p] : 0);
                ASSERT_EQ(book.depth_at(Side::Sell, p), depth[1].count(p) ? depth[1][p] : 0);
            }

            // Best prices, and the book is never crossed.
            const auto bb = book.best_bid();
            const auto ba = book.best_ask();
            ASSERT_EQ(bb.has_value(), !depth[0].empty());
            ASSERT_EQ(ba.has_value(), !depth[1].empty());
            if (bb) {
                ASSERT_EQ(*bb, depth[0].rbegin()->first);
            }
            if (ba) {
                ASSERT_EQ(*ba, depth[1].begin()->first);
            }
            if (bb && ba) {
                ASSERT_LT(*bb, *ba) << "crossed book, seed " << seed << " step " << step;
            }
        }
    }
}

}  // namespace
