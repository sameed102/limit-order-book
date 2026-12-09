#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <vector>

#include "lob/id_table.h"
#include "lob/types.h"

namespace lob {

std::ostream& operator<<(std::ostream& os, const Event& e);

// Single-threaded, deterministic matching engine. Every call appends its output events to `out`
// in the order they happened; nothing else is observable except the query methods below.
class OrderBook {
public:
    void submit(const NewOrder& order, std::vector<Event>& out);
    void cancel(OrderId id, std::vector<Event>& out);
    // `new_qty` is the new *open* quantity. See README for the priority rules.
    void modify(OrderId id, Price new_price, Qty new_qty, std::vector<Event>& out);

    std::optional<Price> best_bid() const;
    std::optional<Price> best_ask() const;
    Qty depth_at(Side side, Price price) const;  // resting quantity at one price level
    Qty volume(Side side) const;                 // total resting quantity on one side
    std::size_t order_count() const { return index_.size(); }

private:
    // Orders live in one contiguous pool and are chained into per-level FIFO queues by index, so a
    // resting order costs no heap allocation. Freed slots are recycled through a free list.
    using Handle = IdTable::Handle;
    static constexpr Handle kNil = IdTable::kNone;

    struct Level {
        Handle head = kNil;  // oldest order = first to trade
        Handle tail = kNil;  // newest order
        Qty total = 0;       // cached sum of the orders' qty
    };
    using Bids = std::map<Price, Level, std::greater<Price>>;  // begin() = best bid
    using Asks = std::map<Price, Level>;                       // begin() = best ask

    struct Node {
        OrderId id;
        Qty qty;
        Price price;
        Level* level;  // std::map nodes are address-stable, so cancel needs no price lookup
        Handle prev;   // doubles as the free-list link while the slot is unused
        Handle next;
        Side side;
    };

    void execute(const NewOrder& order, std::vector<Event>& out);
    void rest(Side side, OrderId id, Price price, Qty qty);
    void erase_resting(Handle h);  // unlinks, drops an emptied level, frees the slot; not the id index

    Handle alloc_node();
    void free_node(Handle h);
    void link_back(Level& level, Handle h);
    void unlink(Level& level, Handle h);

    template <class Book>
    Qty match(Book& book, Side aggressor, OrderId id, Price limit, Qty qty, std::vector<Event>& out);
    template <class Book>
    static Qty available(const Book& book, Side aggressor, Price limit, Qty need);

    Bids bids_;
    Asks asks_;
    std::vector<Node> pool_;
    Handle free_head_ = kNil;
    IdTable index_;  // order id -> pool handle, for O(1) cancel/modify
};

}  // namespace lob
