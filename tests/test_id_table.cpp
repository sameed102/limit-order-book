// IdTable against std::unordered_map under heavy random churn. Small id ranges force long probe
// runs, which is what exercises backward-shift deletion and growth.
#include <gtest/gtest.h>

#include <random>
#include <unordered_map>

#include "lob/id_table.h"

using lob::IdTable;
using lob::OrderId;

namespace {

void churn(std::uint64_t seed, OrderId id_range, bool sparse_ids, int steps) {
    std::mt19937_64 rng(seed);
    IdTable table;
    std::unordered_map<OrderId, IdTable::Handle> model;
    for (int step = 0; step < steps; ++step) {
        OrderId id = rng() % id_range;
        if (sparse_ids) id *= 0x1000000000001ull;  // spread across the 64-bit space
        const auto op = rng() % 3;
        if (op == 0 && !model.count(id)) {
            const auto h = static_cast<IdTable::Handle>(step);
            table.insert(id, h);
            model[id] = h;
        } else if (op == 1) {
            ASSERT_EQ(table.erase(id), model.erase(id) == 1) << "seed " << seed << " step " << step;
        } else {
            const auto it = model.find(id);
            ASSERT_EQ(table.find(id), it == model.end() ? IdTable::kNone : it->second)
                << "seed " << seed << " step " << step;
        }
        ASSERT_EQ(table.size(), model.size());
    }
    for (const auto& [id, h] : model) ASSERT_EQ(table.find(id), h);
}

TEST(IdTable, MatchesUnorderedMapUnderChurn) {
    for (std::uint64_t seed = 1; seed <= 10; ++seed) {
        churn(seed, 300, false, 60000);        // dense, tiny range: constant collisions and deletions
        churn(seed, 20000, false, 100000);     // forces several growths
        churn(seed, 5000, true, 60000);        // large, widely spaced ids
    }
}

TEST(IdTable, SequentialIdsAndFullDrain) {
    IdTable t;
    for (OrderId id = 1; id <= 50000; ++id) t.insert(id, static_cast<IdTable::Handle>(id));
    for (OrderId id = 1; id <= 50000; ++id) ASSERT_EQ(t.find(id), id);
    EXPECT_EQ(t.find(50001), IdTable::kNone);
    for (OrderId id = 1; id <= 50000; ++id) ASSERT_TRUE(t.erase(id));
    EXPECT_EQ(t.size(), 0u);
    EXPECT_FALSE(t.erase(1));
}

}  // namespace
