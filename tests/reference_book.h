#pragma once

#include <algorithm>
#include <optional>
#include <vector>

#include "lob/types.h"

namespace lob::test {

// Deliberately naive reference implementation used as the oracle in differential tests.
// One flat vector per side, kept sorted best-first (equal prices in arrival order), linear scans
// everywhere. It shares no code or data structures with the real engine.
class ReferenceBook {
public:
    void submit(const NewOrder& o, std::vector<Event>& out) {
        if (find(o.id)) return out.push_back(Event::rejected(o.id, RejectReason::DuplicateId));
        if (o.qty <= 0) return out.push_back(Event::rejected(o.id, RejectReason::InvalidQty));
        if (o.type != OrderType::Market && o.price <= 0)
            return out.push_back(Event::rejected(o.id, RejectReason::InvalidPrice));
        if (o.type == OrderType::PostOnly) {
            const auto& opp = side(opposite(o.side));
            if (!opp.empty() && crosses(o.side, o.price, opp.front().price))
                return out.push_back(Event::rejected(o.id, RejectReason::PostOnlyWouldCross));
        }
        out.push_back(Event::accepted(o));
        run(o, out);
    }

    void cancel(OrderId id, std::vector<Event>& out) {
        const auto pos = find(id);
        if (!pos) return out.push_back(Event::rejected(id, RejectReason::UnknownOrder));
        auto& v = side(pos->first);
        const Rest r = v[pos->second];
        out.push_back(Event::cancelled(id, pos->first, r.price, r.qty, CancelReason::UserRequested));
        v.erase(v.begin() + static_cast<std::ptrdiff_t>(pos->second));
    }

    void modify(OrderId id, Price new_price, Qty new_qty, std::vector<Event>& out) {
        const auto pos = find(id);
        if (!pos) return out.push_back(Event::rejected(id, RejectReason::UnknownOrder));
        if (new_qty <= 0) return out.push_back(Event::rejected(id, RejectReason::InvalidQty));
        if (new_price <= 0) return out.push_back(Event::rejected(id, RejectReason::InvalidPrice));
        const Side s = pos->first;
        auto& v = side(s);
        Rest& r = v[pos->second];
        if (new_price == r.price && new_qty <= r.qty) {
            r.qty = new_qty;
            return out.push_back(Event::modified(id, s, new_price, new_qty, true));
        }
        v.erase(v.begin() + static_cast<std::ptrdiff_t>(pos->second));
        out.push_back(Event::modified(id, s, new_price, new_qty, false));
        run({id, s, OrderType::Limit, new_price, new_qty}, out);
    }

    std::optional<Price> best_bid() const {
        return bids_.empty() ? std::nullopt : std::optional<Price>(bids_.front().price);
    }
    std::optional<Price> best_ask() const {
        return asks_.empty() ? std::nullopt : std::optional<Price>(asks_.front().price);
    }
    Qty volume(Side s) const {
        Qty sum = 0;
        for (const Rest& r : side(s)) sum += r.qty;
        return sum;
    }
    std::size_t order_count() const { return bids_.size() + asks_.size(); }

private:
    struct Rest {
        OrderId id;
        Price price;
        Qty qty;
    };

    static Side opposite(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }
    static bool crosses(Side aggressor, Price limit, Price resting) {
        return aggressor == Side::Buy ? limit >= resting : limit <= resting;
    }
    std::vector<Rest>& side(Side s) { return s == Side::Buy ? bids_ : asks_; }
    const std::vector<Rest>& side(Side s) const { return s == Side::Buy ? bids_ : asks_; }

    std::optional<std::pair<Side, std::size_t>> find(OrderId id) const {
        for (Side s : {Side::Buy, Side::Sell}) {
            const auto& v = side(s);
            for (std::size_t i = 0; i < v.size(); ++i)
                if (v[i].id == id) return std::make_pair(s, i);
        }
        return std::nullopt;
    }

    // Insert behind everything at the same price, ahead of anything strictly worse.
    void insert(Side s, const Rest& r) {
        auto& v = side(s);
        std::size_t i = 0;
        while (i < v.size() && !(s == Side::Buy ? r.price > v[i].price : r.price < v[i].price)) ++i;
        v.insert(v.begin() + static_cast<std::ptrdiff_t>(i), r);
    }

    void run(const NewOrder& o, std::vector<Event>& out) {
        auto& opp = side(opposite(o.side));
        const bool market = o.type == OrderType::Market;
        auto takes = [&](const Rest& r) { return market || crosses(o.side, o.price, r.price); };

        if (o.type == OrderType::FOK) {
            Qty can = 0;
            for (const Rest& r : opp) {
                if (!takes(r)) break;
                can += r.qty;
            }
            if (can < o.qty) {
                out.push_back(Event::cancelled(o.id, o.side, o.price, o.qty, CancelReason::FokUnfillable));
                return;
            }
        }

        Qty left = o.qty;
        while (left > 0 && !opp.empty() && takes(opp.front())) {
            Rest& r = opp.front();
            const Qty fill = std::min(left, r.qty);
            out.push_back(Event::trade(o.id, r.id, o.side, r.price, fill));
            left -= fill;
            r.qty -= fill;
            if (r.qty == 0) opp.erase(opp.begin());
        }
        if (left == 0) return;

        if (o.type == OrderType::Limit || o.type == OrderType::PostOnly) {
            insert(o.side, {o.id, o.price, left});
        } else {
            const CancelReason why = market ? CancelReason::MarketRemainder : CancelReason::IocRemainder;
            out.push_back(Event::cancelled(o.id, o.side, o.price, left, why));
        }
    }

    std::vector<Rest> bids_;
    std::vector<Rest> asks_;
};

}  // namespace lob::test
