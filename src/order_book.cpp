#include "lob/order_book.h"

#include <algorithm>
#include <limits>
#include <ostream>

namespace lob {

namespace {

// Does a resting price satisfy the aggressor's limit?
bool crosses(Side aggressor, Price limit, Price resting) {
    return aggressor == Side::Buy ? resting <= limit : resting >= limit;
}

CancelReason remainder_reason(OrderType t) {
    switch (t) {
        case OrderType::Market: return CancelReason::MarketRemainder;
        case OrderType::IOC: return CancelReason::IocRemainder;
        default: return CancelReason::FokUnfillable;
    }
}

}  // namespace

// ---------------------------------------------------------------- matching core

template <class Book>
Qty OrderBook::match(Book& book, Side aggressor, OrderId id, Price limit, Qty qty,
                     std::vector<Event>& out) {
    while (qty > 0 && !book.empty()) {
        auto level_it = book.begin();  // best price on the opposite side
        const Price px = level_it->first;
        if (!crosses(aggressor, limit, px)) break;

        Level& level = level_it->second;
        while (qty > 0 && level.head != kNil) {
            const Handle h = level.head;  // oldest order at this price
            Node& resting = pool_[h];
            const Qty fill = std::min(qty, resting.qty);
            out.push_back(Event::trade(id, resting.id, aggressor, px, fill));  // resting price
            qty -= fill;
            resting.qty -= fill;
            level.total -= fill;
            if (resting.qty == 0) {
                index_.erase(resting.id);
                unlink(level, h);
                free_node(h);
            }
        }
        if (level.head == kNil) book.erase(level_it);
    }
    return qty;
}

// Liquidity the aggressor could take at its limit or better, stopping early once `need` is covered.
template <class Book>
Qty OrderBook::available(const Book& book, Side aggressor, Price limit, Qty need) {
    Qty sum = 0;
    for (const auto& [px, level] : book) {
        if (!crosses(aggressor, limit, px)) break;
        sum += level.total;
        if (sum >= need) break;
    }
    return sum;
}

// Match against the book, then rest or cancel the remainder according to the order type.
// The caller has already validated the order and emitted Accepted (or Modify).
void OrderBook::execute(const NewOrder& o, std::vector<Event>& out) {
    const bool buy = o.side == Side::Buy;
    const Price limit = o.type == OrderType::Market
                            ? (buy ? std::numeric_limits<Price>::max() : std::numeric_limits<Price>::min())
                            : o.price;

    if (o.type == OrderType::FOK) {
        const Qty can = buy ? available(asks_, o.side, limit, o.qty) : available(bids_, o.side, limit, o.qty);
        if (can < o.qty) {
            out.push_back(Event::cancelled(o.id, o.side, o.price, o.qty, CancelReason::FokUnfillable));
            return;
        }
    }

    const Qty left = buy ? match(asks_, o.side, o.id, limit, o.qty, out)
                         : match(bids_, o.side, o.id, limit, o.qty, out);
    if (left == 0) return;

    if (o.type == OrderType::Limit || o.type == OrderType::PostOnly) {
        rest(o.side, o.id, o.price, left);
    } else {
        out.push_back(Event::cancelled(o.id, o.side, o.price, left, remainder_reason(o.type)));
    }
}

OrderBook::Handle OrderBook::alloc_node() {
    if (free_head_ != kNil) {
        const Handle h = free_head_;
        free_head_ = pool_[h].prev;
        return h;
    }
    pool_.emplace_back();
    return static_cast<Handle>(pool_.size() - 1);
}

void OrderBook::free_node(Handle h) {
    pool_[h].prev = free_head_;
    free_head_ = h;
}

void OrderBook::link_back(Level& level, Handle h) {
    pool_[h].prev = level.tail;
    pool_[h].next = kNil;
    if (level.tail != kNil) pool_[level.tail].next = h; else level.head = h;
    level.tail = h;
}

void OrderBook::unlink(Level& level, Handle h) {
    const Node& n = pool_[h];
    if (n.prev != kNil) pool_[n.prev].next = n.next; else level.head = n.next;
    if (n.next != kNil) pool_[n.next].prev = n.prev; else level.tail = n.prev;
}

void OrderBook::rest(Side side, OrderId id, Price price, Qty qty) {
    auto place = [&](auto& book) {
        Level& level = book[price];
        const Handle h = alloc_node();  // may grow pool_, so take the reference afterwards
        pool_[h] = {id, qty, price, &level, kNil, kNil, side};
        link_back(level, h);  // back of the queue: newest, lowest priority
        level.total += qty;
        index_.insert(id, h);
    };
    if (side == Side::Buy) place(bids_); else place(asks_);
}

void OrderBook::erase_resting(Handle h) {
    const Node& n = pool_[h];
    Level& level = *n.level;
    level.total -= n.qty;
    unlink(level, h);
    if (level.head == kNil) {
        if (n.side == Side::Buy) bids_.erase(n.price); else asks_.erase(n.price);
    }
    free_node(h);
}

// ---------------------------------------------------------------- public API

void OrderBook::submit(const NewOrder& o, std::vector<Event>& out) {
    if (index_.find(o.id) != kNil) {
        out.push_back(Event::rejected(o.id, RejectReason::DuplicateId));
        return;
    }
    if (o.qty <= 0) {
        out.push_back(Event::rejected(o.id, RejectReason::InvalidQty));
        return;
    }
    if (o.type != OrderType::Market && o.price <= 0) {
        out.push_back(Event::rejected(o.id, RejectReason::InvalidPrice));
        return;
    }
    if (o.type == OrderType::PostOnly) {
        const auto opposite = o.side == Side::Buy ? best_ask() : best_bid();
        if (opposite && crosses(o.side, o.price, *opposite)) {
            out.push_back(Event::rejected(o.id, RejectReason::PostOnlyWouldCross));
            return;
        }
    }
    out.push_back(Event::accepted(o));
    execute(o, out);
}

void OrderBook::cancel(OrderId id, std::vector<Event>& out) {
    const Handle h = index_.find(id);
    if (h == kNil) {
        out.push_back(Event::rejected(id, RejectReason::UnknownOrder));
        return;
    }
    const Node& n = pool_[h];
    out.push_back(Event::cancelled(id, n.side, n.price, n.qty, CancelReason::UserRequested));
    erase_resting(h);
    index_.erase(id);
}

void OrderBook::modify(OrderId id, Price new_price, Qty new_qty, std::vector<Event>& out) {
    const Handle h = index_.find(id);
    if (h == kNil) {
        out.push_back(Event::rejected(id, RejectReason::UnknownOrder));
        return;
    }
    if (new_qty <= 0) {
        out.push_back(Event::rejected(id, RejectReason::InvalidQty));
        return;
    }
    if (new_price <= 0) {
        out.push_back(Event::rejected(id, RejectReason::InvalidPrice));
        return;
    }

    Node& n = pool_[h];
    if (new_price == n.price && new_qty <= n.qty) {
        // Pure size reduction: edit in place, queue position untouched.
        n.level->total -= n.qty - new_qty;
        n.qty = new_qty;
        out.push_back(Event::modified(id, n.side, new_price, new_qty, true));
        return;
    }

    // Price change or size increase: cancel and re-enter as a fresh limit order (may now cross).
    const Side side = n.side;
    erase_resting(h);
    index_.erase(id);
    out.push_back(Event::modified(id, side, new_price, new_qty, false));
    execute({id, side, OrderType::Limit, new_price, new_qty}, out);
}

// ---------------------------------------------------------------- queries

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

Qty OrderBook::depth_at(Side side, Price price) const {
    if (side == Side::Buy) {
        const auto it = bids_.find(price);
        return it == bids_.end() ? 0 : it->second.total;
    }
    const auto it = asks_.find(price);
    return it == asks_.end() ? 0 : it->second.total;
}

Qty OrderBook::volume(Side side) const {
    Qty sum = 0;
    if (side == Side::Buy) {
        for (const auto& [px, level] : bids_) sum += level.total;
    } else {
        for (const auto& [px, level] : asks_) sum += level.total;
    }
    return sum;
}

// ---------------------------------------------------------------- printing

std::ostream& operator<<(std::ostream& os, const Event& e) {
    const char* side = e.side == Side::Buy ? "BUY" : "SELL";
    switch (e.type) {
        case EventType::Accepted:
            return os << "ACCEPTED #" << e.id << ' ' << side << ' ' << e.qty << " @ " << e.price;
        case EventType::Trade:
            return os << "TRADE    #" << e.id << " x #" << e.resting_id << ' ' << e.qty << " @ " << e.price;
        case EventType::Cancel: {
            static const char* why[] = {"-", "user", "market-remainder", "ioc-remainder", "fok-unfillable"};
            return os << "CANCEL   #" << e.id << ' ' << e.qty << " (" << why[static_cast<int>(e.cancel_reason)] << ')';
        }
        case EventType::Modify:
            return os << "MODIFY   #" << e.id << " -> " << e.qty << " @ " << e.price
                      << (e.priority_kept ? " (keeps priority)" : " (re-entered)");
        case EventType::Reject: {
            static const char* why[] = {"-", "duplicate-id", "invalid-qty", "invalid-price", "unknown-order",
                                        "post-only-would-cross"};
            return os << "REJECT   #" << e.id << " (" << why[static_cast<int>(e.reject_reason)] << ')';
        }
    }
    return os;
}

}  // namespace lob
