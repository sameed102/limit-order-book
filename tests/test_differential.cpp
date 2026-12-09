// Differential test: the same seeded random flow goes through the engine and a naive reference
// book; every output event and the visible book state must match after every operation.
#include <gtest/gtest.h>

#include <vector>

#include "flow.h"
#include "lob/order_book.h"
#include "reference_book.h"

using namespace lob;
using namespace lob::test;

namespace {

constexpr int kSeeds = 40;
constexpr int kOpsPerSeed = 20000;

TEST(Differential, EngineMatchesReferenceOnEveryEvent) {
    for (std::uint64_t seed = 1; seed <= kSeeds; ++seed) {
        OrderBook book;
        ReferenceBook ref;
        FlowGen gen(seed);
        std::vector<Event> got, want;

        for (int step = 0; step < kOpsPerSeed; ++step) {
            const Op op = gen.next();
            got.clear();
            want.clear();
            apply(book, op, got);
            apply(ref, op, want);

            ASSERT_EQ(got, want) << "event mismatch: seed " << seed << " step " << step;
            ASSERT_EQ(book.best_bid(), ref.best_bid()) << "seed " << seed << " step " << step;
            ASSERT_EQ(book.best_ask(), ref.best_ask()) << "seed " << seed << " step " << step;
            ASSERT_EQ(book.volume(Side::Buy), ref.volume(Side::Buy)) << "seed " << seed << " step " << step;
            ASSERT_EQ(book.volume(Side::Sell), ref.volume(Side::Sell)) << "seed " << seed << " step " << step;
            ASSERT_EQ(book.order_count(), ref.order_count()) << "seed " << seed << " step " << step;
        }
    }
}

TEST(Differential, SameSeedGivesIdenticalEventStream) {
    auto run = [](std::uint64_t seed) {
        OrderBook book;
        FlowGen gen(seed);
        std::vector<Event> all;
        for (int i = 0; i < 20000; ++i) apply(book, gen.next(), all);
        return all;
    };
    EXPECT_EQ(run(7), run(7));
    EXPECT_NE(run(7), run(8));
}

}  // namespace
