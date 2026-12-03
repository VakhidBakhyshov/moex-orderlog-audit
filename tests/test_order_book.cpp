#include <gtest/gtest.h>

#include <limits>

#include "olv/order_book.hpp"

using namespace olv;

namespace {

Event ev(Action a, Side s, std::int64_t order_no, std::int64_t price, std::int64_t volume) {
    Event e;
    e.seccode = "TEST";
    e.action = a;
    e.side = s;
    e.order_no = order_no;
    e.price_ticks = price;
    e.volume = volume;
    return e;
}

}  // namespace

template <typename Levels>
class PriceLevelsTest : public ::testing::Test {};
using LevelImpls = ::testing::Types<MapLevels, VectorLevels>;
TYPED_TEST_SUITE(PriceLevelsTest, LevelImpls);

TYPED_TEST(PriceLevelsTest, BidsBestIsHighest) {
    TypeParam bids(Side::Buy);
    bids.add(100, 1);
    bids.add(102, 2);
    bids.add(101, 3);
    bids.add(102, 4);
    EXPECT_EQ(bids.best(), (Level{102, 6}));
    EXPECT_EQ(bids.depth(), 3u);
}

TYPED_TEST(PriceLevelsTest, AsksBestIsLowestAndEmptyLevelsDisappear) {
    TypeParam asks(Side::Sell);
    asks.add(105, 1);
    asks.add(103, 2);
    asks.remove(103, 2);
    EXPECT_EQ(asks.best(), (Level{105, 1}));
    EXPECT_EQ(asks.volume_at(103), 0);
    EXPECT_EQ(asks.depth(), 1u);
}

TYPED_TEST(PriceLevelsTest, VolumeLimitsAreCheckedBeforeMutation) {
    constexpr auto max = std::numeric_limits<std::int64_t>::max();
    TypeParam levels(Side::Buy);
    EXPECT_FALSE(levels.add(0, 1));
    EXPECT_FALSE(levels.add(100, 0));
    EXPECT_FALSE(levels.add(100, -1));
    ASSERT_TRUE(levels.add(100, max - 1));
    ASSERT_TRUE(levels.add(100, 1));
    EXPECT_FALSE(levels.add(100, 1));
    levels.remove(100, std::numeric_limits<std::int64_t>::min());
    EXPECT_EQ(levels.volume_at(100), max);
    EXPECT_EQ(levels.depth(), 1u);
    levels.remove(100, max);
    EXPECT_FALSE(levels.best());
}

TEST(OrderBook, AddCancelFillMaintainsLevels) {
    OrderBook book;
    EXPECT_EQ(book.apply(ev(Action::Add, Side::Buy, 1, 100, 10)).outcome, Outcome::Pass);
    EXPECT_EQ(book.apply(ev(Action::Add, Side::Sell, 2, 101, 5)).outcome, Outcome::Pass);
    EXPECT_EQ(book.apply(ev(Action::Fill, Side::Buy, 1, 100, 4)).outcome, Outcome::Pass);
    EXPECT_EQ(book.best_bid(), (Level{100, 6}));
    EXPECT_EQ(book.apply(ev(Action::Cancel, Side::Sell, 2, 101, 5)).outcome, Outcome::Pass);
    EXPECT_FALSE(book.best_ask());
    EXPECT_EQ(book.live_orders(), 1u);
}

TEST(OrderBook, OverfillIsRepairedByClamping) {
    OrderBook book;
    book.apply(ev(Action::Add, Side::Buy, 1, 100, 10));
    const auto r = book.apply(ev(Action::Fill, Side::Buy, 1, 100, 12));
    EXPECT_EQ(r.outcome, Outcome::Repair);
    EXPECT_TRUE(r.flags & kOverfill);
    EXPECT_EQ(r.applied_volume, 10);
    EXPECT_FALSE(book.best_bid());
    EXPECT_EQ(book.stats().overfills, 1u);
}

TEST(OrderBook, UnknownOrderIsQuarantined) {
    OrderBook book;
    const auto r = book.apply(ev(Action::Cancel, Side::Sell, 42, 100, 1));
    EXPECT_EQ(r.outcome, Outcome::Quarantine);
    EXPECT_TRUE(r.flags & kUnknownOrder);
    EXPECT_EQ(r.applied_volume, 0);
}

TEST(OrderBook, DuplicateAddAndBadVolumeAreRejected) {
    OrderBook book;
    book.apply(ev(Action::Add, Side::Buy, 1, 100, 1));
    EXPECT_EQ(book.apply(ev(Action::Add, Side::Buy, 1, 100, 1)).outcome, Outcome::Reject);
    EXPECT_EQ(book.apply(ev(Action::Add, Side::Buy, 2, 100, 0)).outcome, Outcome::Reject);
    EXPECT_EQ(book.best_bid(), (Level{100, 1}));
}

TEST(OrderBook, CrossedBookIsFlagged) {
    OrderBook book;
    book.apply(ev(Action::Add, Side::Sell, 1, 100, 1));
    const auto r = book.apply(ev(Action::Add, Side::Buy, 2, 100, 1));
    EXPECT_EQ(r.outcome, Outcome::Pass);
    EXPECT_TRUE(r.flags & kCrossedBook);
    EXPECT_TRUE(book.crossed());
}

TEST(OrderBook, MarketSellLifecycleNeverPublishesAZeroAsk) {
    OrderBook book;
    ASSERT_EQ(book.apply(ev(Action::Add, Side::Buy, 1, 100, 10)).applied_volume, 10);
    auto add = book.apply(ev(Action::Add, Side::Sell, 2, 0, 3));
    EXPECT_EQ(add.outcome, Outcome::Pass);
    EXPECT_EQ(add.applied_volume, 3);
    EXPECT_EQ(add.flags, kNone);
    EXPECT_FALSE(book.best_ask());
    EXPECT_EQ(book.live_orders(), 2u);

    Event fill = ev(Action::Fill, Side::Sell, 2, 0, 1);
    fill.trade_price_ticks = 100;
    EXPECT_EQ(book.apply(fill).applied_volume, 1);
    EXPECT_EQ(book.live_orders(), 2u);
    auto cancel = book.apply(ev(Action::Cancel, Side::Sell, 2, 0, 5));
    EXPECT_EQ(cancel.outcome, Outcome::Repair);
    EXPECT_EQ(cancel.flags, kVolumeClamped);
    EXPECT_EQ(cancel.applied_volume, 2);
    EXPECT_EQ(book.live_orders(), 1u);
    EXPECT_FALSE(book.best_ask());
    EXPECT_EQ(book.best_bid(), (Level{100, 10}));
    EXPECT_EQ(book.stats().crossed, 0u);
}

TEST(OrderBook, FullyFilledMarketBuyLeavesNoLiveOrder) {
    OrderBook book;
    book.apply(ev(Action::Add, Side::Buy, 7, 0, 5));
    EXPECT_FALSE(book.best_bid());
    auto fill = book.apply(ev(Action::Fill, Side::Buy, 7, 0, 6));
    EXPECT_EQ(fill.outcome, Outcome::Repair);
    EXPECT_EQ(fill.flags, kOverfill);
    EXPECT_EQ(fill.applied_volume, 5);
    EXPECT_EQ(book.live_orders(), 0u);
    EXPECT_EQ(book.stats().overfills, 1u);
}

TEST(OrderBook, ConflictingSideOrOriginalOrderPriceCannotConsumeVolume) {
    OrderBook book;
    book.apply(ev(Action::Add, Side::Sell, 7, 110, 4));
    for (const Event& e : {ev(Action::Fill, Side::Buy, 7, 110, 1),
                           ev(Action::Cancel, Side::Sell, 7, 111, 4)}) {
        const auto r = book.apply(e);
        EXPECT_EQ(r.outcome, Outcome::Quarantine);
        EXPECT_EQ(r.flags, kOrderMismatch);
        EXPECT_EQ(r.applied_volume, 0);
    }
    EXPECT_EQ(book.best_ask(), (Level{110, 4}));
    EXPECT_EQ(book.live_orders(), 1u);
}

TEST(OrderBook, UnderstatedCancelClosesOnlyTheAffectedOrder) {
    OrderBook book;
    book.apply(ev(Action::Add, Side::Sell, 1, 120, 10));
    book.apply(ev(Action::Add, Side::Sell, 2, 120, 6));
    book.apply(ev(Action::Fill, Side::Sell, 1, 120, 3));
    const auto cancel = book.apply(ev(Action::Cancel, Side::Sell, 1, 120, 2));
    EXPECT_EQ(cancel.outcome, Outcome::Repair);
    EXPECT_EQ(cancel.flags, kCancelResidualMismatch);
    EXPECT_EQ(cancel.applied_volume, 7);
    EXPECT_EQ(book.live_orders(), 1u);
    EXPECT_EQ(book.best_ask(), (Level{120, 6}));
}

TEST(OrderBook, InvalidInputCannotChangeExistingOrders) {
    OrderBook book;
    book.apply(ev(Action::Add, Side::Buy, 1, 100, 10));
    for (const Event& e : {ev(static_cast<Action>(3), Side::Buy, 1, 100, 10),
                           ev(Action::Add, static_cast<Side>(2), 2, 100, 10),
                           ev(Action::Add, Side::Buy, 0, 100, 10),
                           ev(Action::Add, Side::Buy, 2, -1, 10)}) {
        const auto r = book.apply(e);
        EXPECT_EQ(r.outcome, Outcome::Reject);
        EXPECT_EQ(r.flags, kInvalidOrderFields);
        EXPECT_EQ(r.applied_volume, 0);
    }
    EXPECT_EQ(book.best_bid(), (Level{100, 10}));
    EXPECT_EQ(book.live_orders(), 1u);
}

TEST(OrderBook, OverflowRejectsEntireOrderAndItsNumberCanBeReused) {
    constexpr auto max = std::numeric_limits<std::int64_t>::max();
    OrderBook book;
    ASSERT_EQ(book.apply(ev(Action::Add, Side::Buy, 1, 100, max)).applied_volume, max);
    auto extra = book.apply(ev(Action::Add, Side::Buy, 2, 100, 1));
    EXPECT_EQ(extra.outcome, Outcome::Reject);
    EXPECT_EQ(extra.flags, kLevelVolumeOverflow);
    EXPECT_EQ(extra.applied_volume, 0);
    EXPECT_EQ(book.best_bid(), (Level{100, max}));
    EXPECT_EQ(book.live_orders(), 1u);
    book.apply(ev(Action::Fill, Side::Buy, 1, 100, 1));
    EXPECT_EQ(book.apply(ev(Action::Add, Side::Buy, 2, 100, 1)).outcome, Outcome::Pass);
    EXPECT_EQ(book.best_bid(), (Level{100, max}));
}
