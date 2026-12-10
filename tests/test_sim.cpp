// The simulator must be deterministic per seed and must keep the engine and its own bookkeeping in step.
#include <gtest/gtest.h>

#include <vector>

#include "cst_model.h"

using namespace lob;
using lob::sim::CstParams;
using lob::sim::CstSimulator;
using lob::sim::Step;

namespace {

TEST(Simulator, SameSeedGivesIdenticalRun) {
    auto run = [](std::uint64_t seed) {
        CstSimulator sim(CstParams{}, seed);
        std::vector<Event> out, all;
        std::vector<Step> steps;
        for (int i = 0; i < 20000; ++i) {
            out.clear();
            steps.push_back(sim.step(out));
            all.insert(all.end(), out.begin(), out.end());
        }
        return std::make_pair(steps, all);
    };
    const auto a = run(5), b = run(5), c = run(6);
    ASSERT_EQ(a.first.size(), b.first.size());
    for (std::size_t i = 0; i < a.first.size(); ++i) {
        ASSERT_EQ(a.first[i].time, b.first[i].time);
        ASSERT_EQ(a.first[i].id, b.first[i].id);
        ASSERT_EQ(a.first[i].qty, b.first[i].qty);
        ASSERT_EQ(a.first[i].mid_after, b.first[i].mid_after);
    }
    EXPECT_EQ(a.second, b.second);
    EXPECT_NE(a.second, c.second);
}

TEST(Simulator, BookStaysConsistentAndLimitOrdersNeverTrade) {
    CstSimulator sim(CstParams{}, 11);
    std::vector<Event> out;
    double last_time = 0;
    for (int i = 0; i < 50000; ++i) {
        out.clear();
        const Step s = sim.step(out);
        ASSERT_GT(s.time, last_time);  // time strictly advances
        last_time = s.time;

        if (s.kind == Step::Kind::Limit) {
            ASSERT_EQ(s.trades, 0) << "limit orders in the model are non-crossing";
            ASSERT_EQ(out.size(), 1u);
        }
        const OrderBook& b = sim.book();
        ASSERT_EQ(b.order_count(), sim.live_orders());
        ASSERT_EQ(b.volume(Side::Buy) + b.volume(Side::Sell), sim.tracked_volume());
        if (b.best_bid() && b.best_ask()) {
            ASSERT_LT(*b.best_bid(), *b.best_ask());
        }
    }
}

}  // namespace
