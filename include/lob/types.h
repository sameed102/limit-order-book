#pragma once

#include <cstdint>

namespace lob {

// Prices are integer ticks, quantities are integer lots: no floating point anywhere in the engine.
using Price = std::int64_t;
using Qty = std::int64_t;
using OrderId = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };

enum class OrderType : std::uint8_t {
    Limit,     // match what crosses, rest the remainder
    Market,    // match what is available, cancel the remainder (never rests)
    IOC,       // limit price, match what crosses, cancel the remainder
    FOK,       // limit price, fill completely or not at all
    PostOnly,  // rest only; rejected if it would cross the book
};

struct NewOrder {
    OrderId id;
    Side side;
    OrderType type;
    Price price;  // ignored for Market
    Qty qty;
};

enum class EventType : std::uint8_t { Accepted, Trade, Cancel, Modify, Reject };

enum class CancelReason : std::uint8_t { None, UserRequested, MarketRemainder, IocRemainder, FokUnfillable };

enum class RejectReason : std::uint8_t { None, DuplicateId, InvalidQty, InvalidPrice, UnknownOrder, PostOnlyWouldCross };

// One flat record for every output event; which fields are meaningful depends on `type`:
//   Accepted: id, side, price, qty                      (order passed validation)
//   Trade:    id = aggressor, resting_id, side = aggressor side, price = resting price, qty = fill
//   Cancel:   id, side, price, qty = quantity removed, cancel_reason
//   Modify:   id, side, price/qty = new values, priority_kept
//   Reject:   id, reject_reason
struct Event {
    EventType type = EventType::Reject;
    OrderId id = 0;
    OrderId resting_id = 0;
    Side side = Side::Buy;
    Price price = 0;
    Qty qty = 0;
    CancelReason cancel_reason = CancelReason::None;
    RejectReason reject_reason = RejectReason::None;
    bool priority_kept = false;

    static Event accepted(const NewOrder& o) {
        Event e;
        e.type = EventType::Accepted;
        e.id = o.id;
        e.side = o.side;
        e.price = o.price;
        e.qty = o.qty;
        return e;
    }
    static Event trade(OrderId aggressor, OrderId resting, Side aggressor_side, Price px, Qty q) {
        Event e;
        e.type = EventType::Trade;
        e.id = aggressor;
        e.resting_id = resting;
        e.side = aggressor_side;
        e.price = px;
        e.qty = q;
        return e;
    }
    static Event cancelled(OrderId id, Side s, Price px, Qty q, CancelReason why) {
        Event e;
        e.type = EventType::Cancel;
        e.id = id;
        e.side = s;
        e.price = px;
        e.qty = q;
        e.cancel_reason = why;
        return e;
    }
    static Event modified(OrderId id, Side s, Price px, Qty q, bool keeps_priority) {
        Event e;
        e.type = EventType::Modify;
        e.id = id;
        e.side = s;
        e.price = px;
        e.qty = q;
        e.priority_kept = keeps_priority;
        return e;
    }
    static Event rejected(OrderId id, RejectReason why) {
        Event e;
        e.type = EventType::Reject;
        e.id = id;
        e.reject_reason = why;
        return e;
    }
};

inline bool operator==(const Event& a, const Event& b) {
    return a.type == b.type && a.id == b.id && a.resting_id == b.resting_id && a.side == b.side &&
           a.price == b.price && a.qty == b.qty && a.cancel_reason == b.cancel_reason &&
           a.reject_reason == b.reject_reason && a.priority_kept == b.priority_kept;
}
inline bool operator!=(const Event& a, const Event& b) { return !(a == b); }

}  // namespace lob
