#include "MapOrderBook.hpp"
#include "FastOrderBook.hpp"
#include <iostream>
#include <cassert>
#include <memory>
#include <string>
#include <random>
#include <vector>
#include <functional>

using namespace lob;

#define ASSERT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            std::cerr << "Assertion FAILED: " #cond << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
            std::exit(1); \
        } \
    } while (0)

#define ASSERT_EQ(a, b) \
    do { \
        if ((a) != (b)) { \
            std::cerr << "Assertion FAILED: " #a " == " #b " (" << (a) << " != " << (b) << ") at " << __FILE__ << ":" << __LINE__ << std::endl; \
            std::exit(1); \
        } \
    } while (0)

void runTestSuite(const std::string& bookName, std::function<std::unique_ptr<IOrderBook>(PriceBand)> factory) {
    std::cout << "========================================" << std::endl;
    std::cout << "Running test suite for: " << bookName << std::endl;
    std::cout << "========================================" << std::endl;

    // Test 1: Basic Limit Orders and Depth
    {
        std::cout << "  [Test 1] Basic Limit Orders & Depth... ";
        auto book = factory(PriceBand{});
        ASSERT_TRUE(!book->getBestBid().has_value());
        ASSERT_TRUE(!book->getBestAsk().has_value());

        auto res1 = book->addLimitOrder(1, Side::BUY, 10000, 50);
        ASSERT_EQ(res1.status, OrderStatus::NEW);
        ASSERT_EQ(res1.filledQuantity, 0u);
        ASSERT_EQ(book->getBestBid().value(), 10000);
        ASSERT_EQ(book->getTotalBidVolume(), 50u);

        auto res2 = book->addLimitOrder(2, Side::SELL, 10050, 30);
        ASSERT_EQ(res2.status, OrderStatus::NEW);
        ASSERT_EQ(book->getBestAsk().value(), 10050);
        ASSERT_EQ(book->getTotalAskVolume(), 30u);
        ASSERT_EQ(book->getOrderCount(), 2u);

        std::cout << "PASSED" << std::endl;
    }

    // Test 2: Price-Time Priority (FIFO at same level)
    {
        std::cout << "  [Test 2] Price-Time Priority (FIFO at same price)... ";
        auto book = factory(PriceBand{});
        // Resting asks: order 1 (qty 10 @ 101), order 2 (qty 20 @ 101)
        book->addLimitOrder(1, Side::SELL, 10100, 10);
        book->addLimitOrder(2, Side::SELL, 10100, 20);

        // Incoming buy order 3 (qty 15 @ 10100)
        auto res = book->addLimitOrder(3, Side::BUY, 10100, 15);
        ASSERT_EQ(res.status, OrderStatus::FILLED);
        ASSERT_EQ(res.filledQuantity, 15u);
        ASSERT_EQ(res.trades.size(), 2u);

        // Trade 1 must match order 1 fully (10 units)
        ASSERT_EQ(res.trades[0].makerOrderId, 1u);
        ASSERT_EQ(res.trades[0].quantity, 10u);
        ASSERT_EQ(res.trades[0].price, 10100);

        // Trade 2 must match order 2 partially (5 units)
        ASSERT_EQ(res.trades[1].makerOrderId, 2u);
        ASSERT_EQ(res.trades[1].quantity, 5u);
        ASSERT_EQ(res.trades[1].price, 10100);

        // Remaining ask volume at 10100 should be 15 (order 2 remaining)
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 10100), 15u);
        ASSERT_TRUE(!book->hasOrder(1));
        ASSERT_TRUE(book->hasOrder(2));

        std::cout << "PASSED" << std::endl;
    }

    // Test 3: Partial Fill & Queue Priority Retention
    {
        std::cout << "  [Test 3] Partial Fill & Queue Priority Retention... ";
        auto book = factory(PriceBand{});
        // Ask 1: qty 100 @ 5000
        // Ask 2: qty 50 @ 5000
        book->addLimitOrder(1, Side::SELL, 5000, 100);
        book->addLimitOrder(2, Side::SELL, 5000, 50);

        // Buy 3: qty 40 @ 5000 -> partially fills Ask 1 (60 left)
        auto res1 = book->addLimitOrder(3, Side::BUY, 5000, 40);
        ASSERT_EQ(res1.status, OrderStatus::FILLED);
        ASSERT_EQ(res1.trades.size(), 1u);
        ASSERT_EQ(res1.trades[0].makerOrderId, 1u);
        ASSERT_EQ(res1.trades[0].quantity, 40u);
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 5000), 110u);

        // Buy 4: qty 50 @ 5000 -> must STILL match Ask 1 because Ask 1 retains FIFO priority!
        auto res2 = book->addLimitOrder(4, Side::BUY, 5000, 50);
        ASSERT_EQ(res2.status, OrderStatus::FILLED);
        ASSERT_EQ(res2.trades.size(), 1u);
        ASSERT_EQ(res2.trades[0].makerOrderId, 1u);
        ASSERT_EQ(res2.trades[0].quantity, 50u);
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 5000), 60u);

        // Ask 1 now has 10 left.
        // Buy 5: qty 30 @ 5000 -> fills remaining 10 of Ask 1, and 20 of Ask 2!
        auto res3 = book->addLimitOrder(5, Side::BUY, 5000, 30);
        ASSERT_EQ(res3.status, OrderStatus::FILLED);
        ASSERT_EQ(res3.trades.size(), 2u);
        ASSERT_EQ(res3.trades[0].makerOrderId, 1u);
        ASSERT_EQ(res3.trades[0].quantity, 10u);
        ASSERT_EQ(res3.trades[1].makerOrderId, 2u);
        ASSERT_EQ(res3.trades[1].quantity, 20u);

        ASSERT_TRUE(!book->hasOrder(1));
        ASSERT_TRUE(book->hasOrder(2));
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 5000), 30u);

        std::cout << "PASSED" << std::endl;
    }

    // Test 4: Crossing Orders Walking Multiple Price Levels
    {
        std::cout << "  [Test 4] Crossing Orders Across Multiple Price Levels... ";
        auto book = factory(PriceBand{});
        // Resting Asks:
        // 10100: 10
        // 10200: 20
        // 10300: 30
        book->addLimitOrder(1, Side::SELL, 10100, 10);
        book->addLimitOrder(2, Side::SELL, 10200, 20);
        book->addLimitOrder(3, Side::SELL, 10300, 30);

        // Aggressive Limit Buy: 45 units @ 10250
        // Should take 10 @ 10100, 20 @ 10200, remaining 15 cannot cross 10300 -> rests at 10250!
        auto res = book->addLimitOrder(4, Side::BUY, 10250, 45);
        ASSERT_EQ(res.status, OrderStatus::PARTIALLY_FILLED);
        ASSERT_EQ(res.filledQuantity, 30u);
        ASSERT_EQ(res.remainingQuantity, 15u);
        ASSERT_EQ(res.trades.size(), 2u);

        ASSERT_EQ(res.trades[0].makerOrderId, 1u);
        ASSERT_EQ(res.trades[0].price, 10100);
        ASSERT_EQ(res.trades[0].quantity, 10u);

        ASSERT_EQ(res.trades[1].makerOrderId, 2u);
        ASSERT_EQ(res.trades[1].price, 10200);
        ASSERT_EQ(res.trades[1].quantity, 20u);

        // Check book state: Best Bid is now 10250 (qty 15), Best Ask is 10300 (qty 30)
        ASSERT_EQ(book->getBestBid().value(), 10250);
        ASSERT_EQ(book->getVolumeAtPrice(Side::BUY, 10250), 15u);
        ASSERT_EQ(book->getBestAsk().value(), 10300);
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 10300), 30u);

        std::cout << "PASSED" << std::endl;
    }

    // Test 5: Cancels at Front, Middle, Back of Price Level
    {
        std::cout << "  [Test 5] Cancels at Front, Middle, and Back of Queue... ";
        auto book = factory(PriceBand{});
        book->addLimitOrder(10, Side::BUY, 5000, 10); // Front
        book->addLimitOrder(11, Side::BUY, 5000, 20); // Middle
        book->addLimitOrder(12, Side::BUY, 5000, 30); // Back
        ASSERT_EQ(book->getVolumeAtPrice(Side::BUY, 5000), 60u);

        // Cancel Middle (11)
        auto cMid = book->cancelOrder(11);
        ASSERT_EQ(cMid.status, OrderStatus::CANCELLED);
        ASSERT_EQ(cMid.remainingQuantity, 20u);
        ASSERT_EQ(book->getVolumeAtPrice(Side::BUY, 5000), 40u);
        ASSERT_TRUE(!book->hasOrder(11));

        // Sell 15 @ 5000: must match Front (10) for 10 units, then Back (12) for 5 units
        auto sell1 = book->addLimitOrder(13, Side::SELL, 5000, 15);
        ASSERT_EQ(sell1.trades.size(), 2u);
        ASSERT_EQ(sell1.trades[0].makerOrderId, 10u);
        ASSERT_EQ(sell1.trades[0].quantity, 10u);
        ASSERT_EQ(sell1.trades[1].makerOrderId, 12u);
        ASSERT_EQ(sell1.trades[1].quantity, 5u);

        // Order 12 now has 25 units remaining. Cancel Back (12)
        auto cBack = book->cancelOrder(12);
        ASSERT_EQ(cBack.status, OrderStatus::CANCELLED);
        ASSERT_EQ(cBack.remainingQuantity, 25u);
        ASSERT_EQ(book->getVolumeAtPrice(Side::BUY, 5000), 0u);
        ASSERT_TRUE(!book->getBestBid().has_value());

        // Cancel Front test on fresh book:
        book->addLimitOrder(20, Side::BUY, 6000, 100);
        book->addLimitOrder(21, Side::BUY, 6000, 200);
        auto cFront = book->cancelOrder(20);
        ASSERT_EQ(cFront.status, OrderStatus::CANCELLED);
        ASSERT_EQ(book->getVolumeAtPrice(Side::BUY, 6000), 200u);
        ASSERT_TRUE(!book->hasOrder(20));
        ASSERT_TRUE(book->hasOrder(21));

        // Cancelling non-existent order
        auto cFake = book->cancelOrder(99999);
        ASSERT_EQ(cFake.status, OrderStatus::REJECTED);

        // Cancelling already filled/cancelled order
        auto cAgain = book->cancelOrder(20);
        ASSERT_EQ(cAgain.status, OrderStatus::REJECTED);

        std::cout << "PASSED" << std::endl;
    }

    // Test 6: Market Orders
    {
        std::cout << "  [Test 6] Market Orders (Sweeping & Depth Exhaustion)... ";
        auto book = factory(PriceBand{});
        book->addLimitOrder(1, Side::SELL, 100, 10);
        book->addLimitOrder(2, Side::SELL, 101, 15);

        // Market Buy for 20: takes 10 @ 100, 10 @ 101
        auto mkt1 = book->addMarketOrder(3, Side::BUY, 20);
        ASSERT_EQ(mkt1.status, OrderStatus::FILLED);
        ASSERT_EQ(mkt1.filledQuantity, 20u);
        ASSERT_EQ(mkt1.trades.size(), 2u);
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 101), 5u);

        // Market Buy for 50: takes remaining 5 @ 101, exhausts book, 45 cancelled
        auto mkt2 = book->addMarketOrder(4, Side::BUY, 50);
        ASSERT_EQ(mkt2.status, OrderStatus::PARTIALLY_FILLED);
        ASSERT_EQ(mkt2.filledQuantity, 5u);
        ASSERT_EQ(mkt2.remainingQuantity, 45u);
        ASSERT_TRUE(!book->getBestAsk().has_value());
        ASSERT_EQ(book->getTotalAskVolume(), 0u);

        // Market Buy on completely empty book
        auto mkt3 = book->addMarketOrder(5, Side::BUY, 10);
        ASSERT_EQ(mkt3.status, OrderStatus::CANCELLED);
        ASSERT_EQ(mkt3.filledQuantity, 0u);
        ASSERT_EQ(mkt3.remainingQuantity, 10u);

        std::cout << "PASSED" << std::endl;
    }

    // Test 7: IOC (Immediate-or-Cancel) Orders
    {
        std::cout << "  [Test 7] Immediate-or-Cancel (IOC) Orders... ";
        auto book = factory(PriceBand{});
        book->addLimitOrder(1, Side::BUY, 1000, 25);
        book->addLimitOrder(2, Side::BUY, 990, 50);

        // IOC Sell @ 995 for 40 units:
        // Matches 25 @ 1000. Price 990 is below limit 995, so it cannot match.
        // Remaining 15 units must CANCEL immediately, NOT rest on book!
        auto ioc1 = book->addIOCOrder(3, Side::SELL, 995, 40);
        ASSERT_EQ(ioc1.status, OrderStatus::PARTIALLY_FILLED);
        ASSERT_EQ(ioc1.filledQuantity, 25u);
        ASSERT_EQ(ioc1.remainingQuantity, 15u);
        ASSERT_TRUE(!book->hasOrder(3)); // Must not rest on book!
        ASSERT_EQ(book->getTotalAskVolume(), 0u);
        ASSERT_EQ(book->getBestBid().value(), 990);
        ASSERT_EQ(book->getVolumeAtPrice(Side::BUY, 990), 50u);

        // IOC Sell @ 1050 for 10 units: no match, 0 filled, cancelled
        auto ioc2 = book->addIOCOrder(4, Side::SELL, 1050, 10);
        ASSERT_EQ(ioc2.status, OrderStatus::CANCELLED);
        ASSERT_EQ(ioc2.filledQuantity, 0u);
        ASSERT_TRUE(!book->hasOrder(4));

        std::cout << "PASSED" << std::endl;
    }

    // Test 8: Invalid Orders and Duplicates
    {
        std::cout << "  [Test 8] Invalid Orders & Edge Validations... ";
        auto book = factory(PriceBand{});
        // Zero quantity
        auto res1 = book->addLimitOrder(1, Side::BUY, 100, 0);
        ASSERT_EQ(res1.status, OrderStatus::REJECTED);

        // Zero / negative price
        auto res2 = book->addLimitOrder(2, Side::BUY, 0, 10);
        ASSERT_EQ(res2.status, OrderStatus::REJECTED);
        auto res3 = book->addLimitOrder(3, Side::SELL, -5, 10);
        ASSERT_EQ(res3.status, OrderStatus::REJECTED);

        // Valid order
        auto res4 = book->addLimitOrder(100, Side::BUY, 50, 10);
        ASSERT_EQ(res4.status, OrderStatus::NEW);

        // Duplicate order ID
        auto res5 = book->addLimitOrder(100, Side::BUY, 55, 10);
        ASSERT_EQ(res5.status, OrderStatus::REJECTED);

        std::cout << "PASSED" << std::endl;
    }

    // Test 9: Trade Listener Callback
    {
        std::cout << "  [Test 9] Trade Listener Callback Notification... ";
        auto book = factory(PriceBand{});
        std::vector<Trade> recordedTrades;
        book->setTradeListener([&recordedTrades](const Trade& trade) {
            recordedTrades.push_back(trade);
        });

        book->addLimitOrder(1, Side::SELL, 200, 10);
        book->addLimitOrder(2, Side::SELL, 205, 15);
        book->addLimitOrder(3, Side::BUY, 210, 20);

        ASSERT_EQ(recordedTrades.size(), 2u);
        ASSERT_EQ(recordedTrades[0].makerOrderId, 1u);
        ASSERT_EQ(recordedTrades[0].quantity, 10u);
        ASSERT_EQ(recordedTrades[0].price, 200);

        ASSERT_EQ(recordedTrades[1].makerOrderId, 2u);
        ASSERT_EQ(recordedTrades[1].quantity, 10u);
        ASSERT_EQ(recordedTrades[1].price, 205);

        std::cout << "PASSED" << std::endl;
    }

    // Test 10: Order id 0 is reserved and rejected everywhere
    {
        std::cout << "  [Test 10] Reserved order id 0 is rejected... ";
        auto book = factory(PriceBand{});
        auto r = book->addLimitOrder(INVALID_ORDER_ID, Side::BUY, 10000, 10);
        ASSERT_EQ(r.status, OrderStatus::REJECTED);
        ASSERT_TRUE(!book->hasOrder(INVALID_ORDER_ID));
        ASSERT_EQ(book->getOrderCount(), 0u);
        ASSERT_TRUE(!book->getBestBid().has_value());
        ASSERT_EQ(book->getTotalBidVolume(), 0u);

        ASSERT_EQ(book->addIOCOrder(INVALID_ORDER_ID, Side::SELL, 10000, 5).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->addMarketOrder(INVALID_ORDER_ID, Side::SELL, 5).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->cancelOrder(INVALID_ORDER_ID).status, OrderStatus::REJECTED);

        // A rejected id-0 taker must not trade against resting liquidity.
        book->addLimitOrder(1, Side::SELL, 10000, 10);
        ASSERT_EQ(book->addMarketOrder(INVALID_ORDER_ID, Side::BUY, 5).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 10000), 10u);

        // Regression: previously FastOrderBook rested id 0, could not cancel
        // it, and let a second id-0 order in. Now nothing rests, and the book
        // stays fully usable afterwards.
        ASSERT_EQ(book->addLimitOrder(INVALID_ORDER_ID, Side::SELL, 10000, 7).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->getOrderCount(), 1u);
        ASSERT_EQ(book->getTotalAskVolume(), 10u);
        ASSERT_EQ(book->cancelOrder(1).status, OrderStatus::CANCELLED);
        ASSERT_EQ(book->getOrderCount(), 0u);
        ASSERT_TRUE(!book->getBestAsk().has_value());

        std::cout << "PASSED" << std::endl;
    }

    // Test 11: Price band rejects extreme prices instead of allocating
    {
        std::cout << "  [Test 11] Price band: out-of-band prices rejected, edges accepted... ";
        PriceBand band{.minPrice = 9000, .maxPrice = 11000};
        auto book = factory(band);

        // Regression: a single sell at 2e9 ticks used to make FastOrderBook
        // allocate every ladder chunk up to that price (~94 GB, bad_alloc).
        ASSERT_EQ(book->addLimitOrder(1, Side::SELL, 2'000'000'000, 1).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->addLimitOrder(2, Side::BUY, std::numeric_limits<Price>::max(), 1).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->addLimitOrder(3, Side::BUY, 8999, 1).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->addLimitOrder(4, Side::SELL, 11001, 1).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->addLimitOrder(5, Side::BUY, 0, 1).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->addLimitOrder(6, Side::BUY, -5, 1).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->addIOCOrder(7, Side::BUY, 50'000, 1).status, OrderStatus::REJECTED);
        ASSERT_EQ(book->getOrderCount(), 0u);
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 2'000'000'000), 0u);

        // The band edges are inclusive and work like any other price.
        ASSERT_EQ(book->addLimitOrder(10, Side::BUY, 9000, 4).status, OrderStatus::NEW);
        ASSERT_EQ(book->addLimitOrder(11, Side::SELL, 11000, 6).status, OrderStatus::NEW);
        ASSERT_EQ(book->getBestBid().value(), 9000);
        ASSERT_EQ(book->getBestAsk().value(), 11000);
        ASSERT_EQ(book->getVolumeAtPrice(Side::BUY, 9000), 4u);
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 11000), 6u);

        // A market order has no price and is unaffected by the band.
        auto m = book->addMarketOrder(12, Side::BUY, 6);
        ASSERT_EQ(m.status, OrderStatus::FILLED);
        ASSERT_EQ(m.trades.size(), 1u);
        ASSERT_EQ(m.trades[0].price, 11000);

        std::cout << "PASSED" << std::endl;
    }

    // Test 12: A band far from zero (index is relative to minPrice)
    {
        std::cout << "  [Test 12] Price band with large base price... ";
        PriceBand band{.minPrice = 5'000'000'000, .maxPrice = 5'000'200'000};
        auto book = factory(band);
        ASSERT_EQ(book->addLimitOrder(1, Side::SELL, 5'000'100'001, 10).status, OrderStatus::NEW);
        ASSERT_EQ(book->addLimitOrder(2, Side::SELL, 5'000'100'000, 10).status, OrderStatus::NEW);
        ASSERT_EQ(book->addLimitOrder(3, Side::BUY, 5'000'000'000, 10).status, OrderStatus::NEW);
        ASSERT_EQ(book->getBestAsk().value(), 5'000'100'000);
        auto r = book->addLimitOrder(4, Side::BUY, 5'000'100'001, 15);
        ASSERT_EQ(r.status, OrderStatus::FILLED);
        ASSERT_EQ(r.trades.size(), 2u);
        ASSERT_EQ(r.trades[0].makerOrderId, 2u);
        ASSERT_EQ(r.trades[1].makerOrderId, 1u);
        ASSERT_EQ(book->getVolumeAtPrice(Side::SELL, 5'000'100'001), 5u);
        ASSERT_EQ(book->getBestBid().value(), 5'000'000'000);
        std::cout << "PASSED" << std::endl;
    }

    // Test 13: Invalid bands are refused at construction
    {
        std::cout << "  [Test 13] Invalid price band throws... ";
        bool threw = false;
        try { factory(PriceBand{.minPrice = 0, .maxPrice = 10}); } catch (const std::invalid_argument&) { threw = true; }
        ASSERT_TRUE(threw);
        threw = false;
        try { factory(PriceBand{.minPrice = 100, .maxPrice = 99}); } catch (const std::invalid_argument&) { threw = true; }
        ASSERT_TRUE(threw);
        std::cout << "PASSED" << std::endl;
    }

    std::cout << ">>> All tests passed for " << bookName << "!\n" << std::endl;
}

// FastOrderBook only allocates the ladder chunks it actually touches.
void testFastOrderBookLadderMemoryIsBounded() {
    std::cout << "  [Fast] Ladder memory stays bounded on extreme prices... ";
    FastOrderBook book; // default band
    ASSERT_EQ(book.allocatedLadderChunks(), 0u);
    book.addLimitOrder(1, Side::BUY, 10000, 1);
    book.addLimitOrder(2, Side::SELL, 10001, 1);
    ASSERT_EQ(book.allocatedLadderChunks(), 2u); // one bid chunk, one ask chunk
    // Out-of-band prices are rejected without touching the ladder.
    ASSERT_EQ(book.addLimitOrder(3, Side::SELL, 2'000'000'000, 1).status, OrderStatus::REJECTED);
    ASSERT_EQ(book.addLimitOrder(4, Side::BUY, book.priceBand().maxPrice + 1, 1).status, OrderStatus::REJECTED);
    ASSERT_EQ(book.allocatedLadderChunks(), 2u);
    // The top of the band is reachable and costs exactly one more chunk.
    ASSERT_EQ(book.addLimitOrder(5, Side::SELL, book.priceBand().maxPrice, 1).status, OrderStatus::NEW);
    ASSERT_EQ(book.allocatedLadderChunks(), 3u);
    std::cout << "PASSED" << std::endl;
}

// Random order flow (including id 0, reused ids and out-of-band prices) must
// produce identical results in both books.
void testDifferentialRandomFlow() {
    std::cout << "  [Diff] MapOrderBook vs FastOrderBook on random flow... ";
    PriceBand band{.minPrice = 900, .maxPrice = 1100};
    MapOrderBook ref(band);
    FastOrderBook fast(band);
    std::mt19937_64 rng(7);
    std::uniform_int_distribution<int> kind(0, 99);
    std::uniform_int_distribution<Price> price(880, 1120);
    std::uniform_int_distribution<Quantity> qty(1, 20);
    std::uniform_int_distribution<OrderId> id(0, 3000);
    for (int i = 0; i < 200000; ++i) {
        const int k = kind(rng);
        const Side side = (rng() & 1) ? Side::BUY : Side::SELL;
        const OrderId oid = id(rng);
        OrderResult a, b;
        if (k < 55) {
            const Price p = price(rng); const Quantity q = qty(rng);
            a = ref.addLimitOrder(oid, side, p, q); b = fast.addLimitOrder(oid, side, p, q);
        } else if (k < 85) {
            a = ref.cancelOrder(oid); b = fast.cancelOrder(oid);
        } else if (k < 93) {
            const Quantity q = qty(rng);
            a = ref.addMarketOrder(oid, side, q); b = fast.addMarketOrder(oid, side, q);
        } else {
            const Price p = price(rng); const Quantity q = qty(rng);
            a = ref.addIOCOrder(oid, side, p, q); b = fast.addIOCOrder(oid, side, p, q);
        }
        ASSERT_EQ(a.status, b.status);
        ASSERT_EQ(a.filledQuantity, b.filledQuantity);
        ASSERT_EQ(a.trades.size(), b.trades.size());
        for (size_t t = 0; t < a.trades.size(); ++t) {
            ASSERT_EQ(a.trades[t].makerOrderId, b.trades[t].makerOrderId);
            ASSERT_EQ(a.trades[t].price, b.trades[t].price);
            ASSERT_EQ(a.trades[t].quantity, b.trades[t].quantity);
        }
        ASSERT_EQ(ref.getOrderCount(), fast.getOrderCount());
        ASSERT_EQ(ref.getTotalBidVolume(), fast.getTotalBidVolume());
        ASSERT_EQ(ref.getTotalAskVolume(), fast.getTotalAskVolume());
        ASSERT_TRUE(ref.getBestBid() == fast.getBestBid());
        ASSERT_TRUE(ref.getBestAsk() == fast.getBestAsk());
    }
    ASSERT_TRUE(ref.getBidDepth(1000) == fast.getBidDepth(1000));
    ASSERT_TRUE(ref.getAskDepth(1000) == fast.getAskDepth(1000));
    std::cout << "PASSED" << std::endl;
}

int main() {
    std::cout << "Starting Matching Engine Unit Tests...\n" << std::endl;

    runTestSuite("MapOrderBook (Baseline)", [](PriceBand band) {
        return std::make_unique<MapOrderBook>(band);
    });

    runTestSuite("FastOrderBook (Optimized)", [](PriceBand band) {
        return std::make_unique<FastOrderBook>(band);
    });

    std::cout << "========================================" << std::endl;
    std::cout << "Running cross-implementation tests" << std::endl;
    std::cout << "========================================" << std::endl;
    testFastOrderBookLadderMemoryIsBounded();
    testDifferentialRandomFlow();

    std::cout << "=====================================================" << std::endl;
    std::cout << "All test suites passed." << std::endl;
    std::cout << "=====================================================" << std::endl;
    return 0;
}
