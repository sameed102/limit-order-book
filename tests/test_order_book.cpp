// Hand-written edge-case tests. Each asserts the exact event stream, so they double as documentation.
#include <gtest/gtest.h>

#include <vector>

#include "lob/order_book.h"

using namespace lob;
using Events = std::vector<Event>;

namespace {

constexpr Side B = Side::Buy;
constexpr Side S = Side::Sell;

Event acc(OrderId id, Side s, Price px, Qty q, OrderType t = OrderType::Limit) {
    return Event::accepted({id, s, t, px, q});
}
Event trade(OrderId aggressor, OrderId resting, Side s, Price px, Qty q) {
    return Event::trade(aggressor, resting, s, px, q);
}
Event canc(OrderId id, Side s, Price px, Qty q, CancelReason why) { return Event::cancelled(id, s, px, q, why); }
Event rej(OrderId id, RejectReason why) { return Event::rejected(id, why); }
Event mod(OrderId id, Side s, Price px, Qty q, bool keeps) { return Event::modified(id, s, px, q, keeps); }

class BookTest : public ::testing::Test {
protected:
    Events sub(OrderId id, Side s, OrderType t, Price px, Qty q) {
        Events out;
        book.submit({id, s, t, px, q}, out);
        return out;
    }
    Events limit(OrderId id, Side s, Price px, Qty q) { return sub(id, s, OrderType::Limit, px, q); }
    Events cancel(OrderId id) {
        Events out;
        book.cancel(id, out);
        return out;
    }
    Events modify(OrderId id, Price px, Qty q) {
        Events out;
        book.modify(id, px, q, out);
        return out;
    }
    OrderBook book;
};

// ------------------------------------------------------------------ empty book

TEST_F(BookTest, EmptyBook) {
    EXPECT_FALSE(book.best_bid());
    EXPECT_FALSE(book.best_ask());
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_EQ(cancel(1), Events{rej(1, RejectReason::UnknownOrder)});
    EXPECT_EQ(modify(1, 100, 5), Events{rej(1, RejectReason::UnknownOrder)});
}

TEST_F(BookTest, MarketOrderOnEmptySideIsCancelledWhole) {
    EXPECT_EQ(sub(1, B, OrderType::Market, 0, 5),
              (Events{acc(1, B, 0, 5, OrderType::Market), canc(1, B, 0, 5, CancelReason::MarketRemainder)}));
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, MarketOrderDoesNotHitSameSide) {
    limit(1, B, 100, 5);
    EXPECT_EQ(sub(2, B, OrderType::Market, 0, 5),
              (Events{acc(2, B, 0, 5, OrderType::Market), canc(2, B, 0, 5, CancelReason::MarketRemainder)}));
    EXPECT_EQ(book.depth_at(B, 100), 5);
}

// ------------------------------------------------------------------ limit orders and matching

TEST_F(BookTest, NonCrossingLimitRests) {
    EXPECT_EQ(limit(1, B, 99, 10), Events{acc(1, B, 99, 10)});
    EXPECT_EQ(limit(2, S, 101, 10), Events{acc(2, S, 101, 10)});
    EXPECT_EQ(book.best_bid(), 99);
    EXPECT_EQ(book.best_ask(), 101);
}

TEST_F(BookTest, FullFillTradesAtRestingPrice) {
    limit(1, S, 100, 10);
    EXPECT_EQ(limit(2, B, 105, 10), (Events{acc(2, B, 105, 10), trade(2, 1, B, 100, 10)}));
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, AggressiveSellTradesAtRestingBidPrice) {
    limit(1, B, 100, 10);
    EXPECT_EQ(limit(2, S, 95, 10), (Events{acc(2, S, 95, 10), trade(2, 1, S, 100, 10)}));
}

TEST_F(BookTest, PartialFillLeavesRestingRemainder) {
    limit(1, S, 100, 10);
    EXPECT_EQ(limit(2, B, 100, 4), (Events{acc(2, B, 100, 4), trade(2, 1, B, 100, 4)}));
    EXPECT_EQ(book.depth_at(S, 100), 6);
    EXPECT_EQ(book.order_count(), 1u);
}

TEST_F(BookTest, PartialFillRestsIncomingRemainder) {
    limit(1, S, 100, 4);
    EXPECT_EQ(limit(2, B, 100, 10), (Events{acc(2, B, 100, 10), trade(2, 1, B, 100, 4)}));
    EXPECT_EQ(book.best_bid(), 100);
    EXPECT_EQ(book.depth_at(B, 100), 6);
    EXPECT_FALSE(book.best_ask());
}

TEST_F(BookTest, MultipleFillsAcrossLevels) {
    limit(1, S, 100, 5);
    limit(2, S, 101, 5);
    limit(3, S, 102, 5);
    EXPECT_EQ(limit(4, B, 101, 12),
              (Events{acc(4, B, 101, 12), trade(4, 1, B, 100, 5), trade(4, 2, B, 101, 5)}));
    EXPECT_EQ(book.best_bid(), 101);
    EXPECT_EQ(book.depth_at(B, 101), 2);
    EXPECT_EQ(book.best_ask(), 102);
}

TEST_F(BookTest, SweepsBestPriceFirstRegardlessOfArrivalOrder) {
    limit(1, S, 102, 5);
    limit(2, S, 100, 5);
    limit(3, S, 101, 5);
    EXPECT_EQ(sub(4, B, OrderType::Market, 0, 15),
              (Events{acc(4, B, 0, 15, OrderType::Market), trade(4, 2, B, 100, 5), trade(4, 3, B, 101, 5),
                      trade(4, 1, B, 102, 5)}));
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, SweepingBidsMirrorsAsks) {
    limit(1, B, 98, 5);
    limit(2, B, 100, 5);
    limit(3, B, 99, 5);
    EXPECT_EQ(sub(4, S, OrderType::Market, 0, 12),
              (Events{acc(4, S, 0, 12, OrderType::Market), trade(4, 2, S, 100, 5), trade(4, 3, S, 99, 5),
                      trade(4, 1, S, 98, 2)}));
    EXPECT_EQ(book.depth_at(B, 98), 3);
}

TEST_F(BookTest, LimitDoesNotTradeThroughItsLimit) {
    limit(1, S, 100, 5);
    limit(2, S, 103, 5);
    EXPECT_EQ(limit(3, B, 101, 20), (Events{acc(3, B, 101, 20), trade(3, 1, B, 100, 5)}));
    EXPECT_EQ(book.best_bid(), 101);
    EXPECT_EQ(book.best_ask(), 103);
}

TEST_F(BookTest, MarketOrderPartialFillCancelsRemainder) {
    limit(1, S, 100, 3);
    EXPECT_EQ(sub(2, B, OrderType::Market, 0, 10),
              (Events{acc(2, B, 0, 10, OrderType::Market), trade(2, 1, B, 100, 3),
                      canc(2, B, 0, 7, CancelReason::MarketRemainder)}));
    EXPECT_EQ(book.order_count(), 0u);
}

// ------------------------------------------------------------------ time priority and cancels

TEST_F(BookTest, SamePriceFillsInArrivalOrder) {
    limit(1, B, 100, 5);
    limit(2, B, 100, 5);
    EXPECT_EQ(limit(3, S, 100, 7), (Events{acc(3, S, 100, 7), trade(3, 1, S, 100, 5), trade(3, 2, S, 100, 2)}));
    EXPECT_EQ(book.depth_at(B, 100), 3);
}

TEST_F(BookTest, CancelAtSamePriceKeepsOthersInOrder) {
    limit(1, B, 100, 5);
    limit(2, B, 100, 5);
    limit(3, B, 100, 5);
    EXPECT_EQ(cancel(2), Events{canc(2, B, 100, 5, CancelReason::UserRequested)});
    EXPECT_EQ(book.depth_at(B, 100), 10);
    EXPECT_EQ(limit(4, S, 100, 10), (Events{acc(4, S, 100, 10), trade(4, 1, S, 100, 5), trade(4, 3, S, 100, 5)}));
}

TEST_F(BookTest, CancelLastOrderRemovesLevel) {
    limit(1, B, 100, 5);
    limit(2, B, 99, 5);
    cancel(1);
    EXPECT_EQ(book.best_bid(), 99);
    EXPECT_EQ(book.depth_at(B, 100), 0);
}

TEST_F(BookTest, CancelPartiallyFilledOrderReportsRemainingQty) {
    limit(1, S, 100, 10);
    limit(2, B, 100, 4);
    EXPECT_EQ(cancel(1), Events{canc(1, S, 100, 6, CancelReason::UserRequested)});
}

TEST_F(BookTest, CancelTwiceAndCancelFilledAreRejected) {
    limit(1, B, 100, 5);
    limit(2, S, 100, 5);  // fills #1
    EXPECT_EQ(cancel(1), Events{rej(1, RejectReason::UnknownOrder)});
    limit(3, B, 99, 5);
    cancel(3);
    EXPECT_EQ(cancel(3), Events{rej(3, RejectReason::UnknownOrder)});
}

// ------------------------------------------------------------------ modify

TEST_F(BookTest, ModifyReduceKeepsPriority) {
    limit(1, B, 100, 10);
    limit(2, B, 100, 10);
    EXPECT_EQ(modify(1, 100, 4), Events{mod(1, B, 100, 4, true)});
    EXPECT_EQ(book.depth_at(B, 100), 14);
    EXPECT_EQ(limit(3, S, 100, 10), (Events{acc(3, S, 100, 10), trade(3, 1, S, 100, 4), trade(3, 2, S, 100, 6)}));
}

TEST_F(BookTest, ModifyToSameQtyKeepsPriority) {
    limit(1, B, 100, 10);
    limit(2, B, 100, 10);
    EXPECT_EQ(modify(1, 100, 10), Events{mod(1, B, 100, 10, true)});
    EXPECT_EQ(limit(3, S, 100, 5), (Events{acc(3, S, 100, 5), trade(3, 1, S, 100, 5)}));
}

TEST_F(BookTest, ModifyIncreaseLosesPriority) {
    limit(1, B, 100, 10);
    limit(2, B, 100, 10);
    EXPECT_EQ(modify(1, 100, 15), Events{mod(1, B, 100, 15, false)});
    EXPECT_EQ(book.depth_at(B, 100), 25);
    EXPECT_EQ(limit(3, S, 100, 10), (Events{acc(3, S, 100, 10), trade(3, 2, S, 100, 10)}));
}

TEST_F(BookTest, ModifyPriceChangeMovesOrderAndLosesPriority) {
    limit(1, B, 100, 5);
    limit(2, B, 99, 5);
    EXPECT_EQ(modify(1, 99, 5), Events{mod(1, B, 99, 5, false)});
    EXPECT_EQ(book.depth_at(B, 100), 0);
    EXPECT_EQ(book.depth_at(B, 99), 10);
    EXPECT_EQ(book.best_bid(), 99);
    // #1 re-entered behind #2 at 99
    EXPECT_EQ(limit(3, S, 99, 5), (Events{acc(3, S, 99, 5), trade(3, 2, S, 99, 5)}));
}

TEST_F(BookTest, ModifyToCrossingPriceTrades) {
    limit(1, B, 99, 5);
    limit(2, S, 100, 5);
    EXPECT_EQ(modify(1, 100, 5), (Events{mod(1, B, 100, 5, false), trade(1, 2, B, 100, 5)}));
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, ModifyPartialFillOnReEntryRestsRemainder) {
    limit(1, B, 99, 5);
    limit(2, S, 100, 3);
    EXPECT_EQ(modify(1, 100, 5), (Events{mod(1, B, 100, 5, false), trade(1, 2, B, 100, 3)}));
    EXPECT_EQ(book.depth_at(B, 100), 2);
}

TEST_F(BookTest, ModifyRejects) {
    limit(1, B, 100, 5);
    EXPECT_EQ(modify(9, 100, 5), Events{rej(9, RejectReason::UnknownOrder)});
    EXPECT_EQ(modify(1, 100, 0), Events{rej(1, RejectReason::InvalidQty)});
    EXPECT_EQ(modify(1, 0, 5), Events{rej(1, RejectReason::InvalidPrice)});
    EXPECT_EQ(book.depth_at(B, 100), 5);  // unchanged
}

TEST_F(BookTest, ModifyFilledOrderIsRejected) {
    limit(1, B, 100, 5);
    limit(2, S, 100, 5);
    EXPECT_EQ(modify(1, 100, 3), Events{rej(1, RejectReason::UnknownOrder)});
}

// ------------------------------------------------------------------ IOC

TEST_F(BookTest, IocPartialFillCancelsRemainder) {
    limit(1, S, 100, 5);
    EXPECT_EQ(sub(2, B, OrderType::IOC, 100, 8),
              (Events{acc(2, B, 100, 8, OrderType::IOC), trade(2, 1, B, 100, 5),
                      canc(2, B, 100, 3, CancelReason::IocRemainder)}));
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, IocWithNothingToTakeIsCancelledAndNeverRests) {
    limit(1, S, 105, 5);
    EXPECT_EQ(sub(2, B, OrderType::IOC, 100, 8),
              (Events{acc(2, B, 100, 8, OrderType::IOC), canc(2, B, 100, 8, CancelReason::IocRemainder)}));
    EXPECT_FALSE(book.best_bid());
}

TEST_F(BookTest, IocFullFillHasNoCancel) {
    limit(1, S, 100, 5);
    EXPECT_EQ(sub(2, B, OrderType::IOC, 100, 5),
              (Events{acc(2, B, 100, 5, OrderType::IOC), trade(2, 1, B, 100, 5)}));
}

// ------------------------------------------------------------------ FOK

TEST_F(BookTest, FokFillsAcrossLevelsWhenFullyAvailable) {
    limit(1, S, 100, 5);
    limit(2, S, 101, 5);
    EXPECT_EQ(sub(3, B, OrderType::FOK, 101, 10),
              (Events{acc(3, B, 101, 10, OrderType::FOK), trade(3, 1, B, 100, 5), trade(3, 2, B, 101, 5)}));
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, FokInsufficientLiquidityTradesNothing) {
    limit(1, S, 100, 5);
    EXPECT_EQ(sub(2, B, OrderType::FOK, 100, 10),
              (Events{acc(2, B, 100, 10, OrderType::FOK), canc(2, B, 100, 10, CancelReason::FokUnfillable)}));
    EXPECT_EQ(book.depth_at(S, 100), 5);  // untouched
    EXPECT_FALSE(book.best_bid());
}

TEST_F(BookTest, FokIgnoresLiquidityBeyondItsLimit) {
    limit(1, S, 100, 5);
    limit(2, S, 102, 5);
    EXPECT_EQ(sub(3, B, OrderType::FOK, 101, 10),
              (Events{acc(3, B, 101, 10, OrderType::FOK), canc(3, B, 101, 10, CancelReason::FokUnfillable)}));
    EXPECT_EQ(book.volume(S), 10);
}

TEST_F(BookTest, FokExactlyAvailableQuantityFills) {
    limit(1, B, 100, 7);
    EXPECT_EQ(sub(2, S, OrderType::FOK, 100, 7),
              (Events{acc(2, S, 100, 7, OrderType::FOK), trade(2, 1, S, 100, 7)}));
}

// ------------------------------------------------------------------ post-only

TEST_F(BookTest, PostOnlyRestsWhenNotCrossing) {
    limit(1, S, 101, 5);
    EXPECT_EQ(sub(2, B, OrderType::PostOnly, 100, 5), Events{acc(2, B, 100, 5, OrderType::PostOnly)});
    EXPECT_EQ(book.best_bid(), 100);
}

TEST_F(BookTest, PostOnlyRejectedWhenItWouldCross) {
    limit(1, S, 100, 5);
    EXPECT_EQ(sub(2, B, OrderType::PostOnly, 101, 5), Events{rej(2, RejectReason::PostOnlyWouldCross)});
    EXPECT_EQ(sub(3, B, OrderType::PostOnly, 100, 5), Events{rej(3, RejectReason::PostOnlyWouldCross)});  // touching
    EXPECT_EQ(book.depth_at(S, 100), 5);
    EXPECT_EQ(book.order_count(), 1u);
}

TEST_F(BookTest, PostOnlySellMirrorsBuy) {
    limit(1, B, 100, 5);
    EXPECT_EQ(sub(2, S, OrderType::PostOnly, 100, 5), Events{rej(2, RejectReason::PostOnlyWouldCross)});
    EXPECT_EQ(sub(3, S, OrderType::PostOnly, 101, 5), Events{acc(3, S, 101, 5, OrderType::PostOnly)});
}

TEST_F(BookTest, RestingPostOnlyIsMatchedLikeAnyOther) {
    sub(1, B, OrderType::PostOnly, 100, 5);
    EXPECT_EQ(limit(2, S, 100, 5), (Events{acc(2, S, 100, 5), trade(2, 1, S, 100, 5)}));
}

// ------------------------------------------------------------------ validation

TEST_F(BookTest, InvalidOrdersAreRejectedAndLeaveBookUntouched) {
    EXPECT_EQ(limit(1, B, 100, 0), Events{rej(1, RejectReason::InvalidQty)});
    EXPECT_EQ(limit(2, B, 100, -5), Events{rej(2, RejectReason::InvalidQty)});
    EXPECT_EQ(limit(3, B, 0, 5), Events{rej(3, RejectReason::InvalidPrice)});
    EXPECT_EQ(limit(4, B, -1, 5), Events{rej(4, RejectReason::InvalidPrice)});
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, DuplicateLiveIdIsRejected) {
    limit(1, B, 100, 5);
    EXPECT_EQ(limit(1, S, 101, 5), Events{rej(1, RejectReason::DuplicateId)});
    EXPECT_EQ(book.order_count(), 1u);
}

TEST_F(BookTest, IdCanBeReusedOnceOrderIsGone) {
    limit(1, B, 100, 5);
    limit(2, S, 100, 5);  // fills #1
    EXPECT_EQ(limit(1, B, 100, 5), Events{acc(1, B, 100, 5)});
}

}  // namespace
