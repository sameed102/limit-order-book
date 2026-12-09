#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "lob/types.h"

// Frozen copy of the Stage 1/2 engine (git tag baseline-v1), kept only so the benchmark can compare
// it against the optimized engine in one binary. Do not edit.
namespace lob::baseline {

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
    struct Order {
        OrderId id;
        Qty qty;
    };
    struct Level {
        std::list<Order> orders;  // FIFO: front = oldest = first to trade
        Qty total = 0;            // cached sum of orders' qty
    };
    using Bids = std::map<Price, Level, std::greater<Price>>;  // begin() = best bid
    using Asks = std::map<Price, Level>;                       // begin() = best ask

    // Where a resting order lives; lets cancel/modify jump straight to it.
    struct Locator {
        Side side;
        Price price;
        std::list<Order>::iterator it;
    };

    void execute(const NewOrder& order, std::vector<Event>& out);
    void rest(Side side, OrderId id, Price price, Qty qty);
    void erase_resting(const Locator& loc);

    template <class Book>
    Qty match(Book& book, Side aggressor, OrderId id, Price limit, Qty qty, std::vector<Event>& out);
    template <class Book>
    static Qty available(const Book& book, Side aggressor, Price limit, Qty need);

    Bids bids_;
    Asks asks_;
    std::unordered_map<OrderId, Locator> index_;
};

}  // namespace lob::baseline
