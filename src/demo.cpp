// Small scripted walkthrough of the engine: prints each input and the events it produced.
#include <iostream>

#include "lob/order_book.h"

using namespace lob;

namespace {

OrderBook book;

void show(const char* what, const std::vector<Event>& events) {
    std::cout << "> " << what << '\n';
    for (const auto& e : events) std::cout << "    " << e << '\n';
}

void submit(const char* what, NewOrder o) {
    std::vector<Event> out;
    book.submit(o, out);
    show(what, out);
}

void top() {
    std::cout << "  [book] bid=";
    if (auto b = book.best_bid()) std::cout << *b; else std::cout << "-";
    std::cout << " ask=";
    if (auto a = book.best_ask()) std::cout << *a; else std::cout << "-";
    std::cout << "\n\n";
}

}  // namespace

int main() {
    submit("limit  #1 BUY 10 @ 100", {1, Side::Buy, OrderType::Limit, 100, 10});
    submit("limit  #2 BUY  5 @ 100 (same price, behind #1)", {2, Side::Buy, OrderType::Limit, 100, 5});
    submit("limit  #3 SELL 8 @ 105", {3, Side::Sell, OrderType::Limit, 105, 8});
    top();

    submit("limit  #4 SELL 12 @ 99 (crosses: fills #1 then part of #2, at 100)",
           {4, Side::Sell, OrderType::Limit, 99, 12});
    top();

    submit("post-only #5 BUY 3 @ 105 (would cross #3)", {5, Side::Buy, OrderType::PostOnly, 105, 3});
    submit("FOK    #6 BUY 20 @ 105 (only 8 available)", {6, Side::Buy, OrderType::FOK, 105, 20});
    submit("IOC    #7 BUY 20 @ 105 (fills 8, cancels 12)", {7, Side::Buy, OrderType::IOC, 105, 20});
    submit("market #8 SELL 10 (hits #2 for 3, rest cancelled)", {8, Side::Sell, OrderType::Market, 0, 10});
    top();

    std::vector<Event> out;
    book.submit({9, Side::Buy, OrderType::Limit, 98, 10}, out);
    book.submit({10, Side::Buy, OrderType::Limit, 98, 10}, out);
    out.clear();
    book.modify(9, 98, 4, out);
    show("modify #9 qty 10 -> 4 (keeps priority)", out);
    out.clear();
    book.modify(10, 98, 20, out);
    show("modify #10 qty 10 -> 20 (loses priority)", out);
    out.clear();
    book.cancel(9, out);
    book.cancel(9, out);
    show("cancel #9 twice", out);
    top();
    return 0;
}
