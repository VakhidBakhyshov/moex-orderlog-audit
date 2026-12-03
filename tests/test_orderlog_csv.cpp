#include <gtest/gtest.h>

#include <fstream>
#include <sstream>

#include "olv/order_book.hpp"
#include "olv/orderlog_csv.hpp"

using namespace olv;

TEST(OrderLogCsv, ParsesRowAndSkipsHeader) {
    std::istringstream in(
        "NO,SECCODE,BUYSELL,TIME,ORDERNO,ACTION,PRICE,VOLUME,TRADENO,TRADEPRICE\n"
        "7,SBER,S,100000001,2,2,250.10,3,1001,250.10\r\n");
    const auto r = read_orderlog(in, "0.01");
    ASSERT_EQ(r.events.size(), 1u);
    const Event& e = r.events[0];
    EXPECT_EQ(e.no, 7);
    EXPECT_EQ(e.seccode, "SBER");
    EXPECT_EQ(e.side, Side::Sell);
    EXPECT_EQ(e.action, Action::Fill);
    EXPECT_EQ(e.price_ticks, 25010);
    EXPECT_EQ(e.trade_no, 1001);
    EXPECT_TRUE(r.rejected_lines.empty());
}

TEST(OrderLogCsv, ReportsMalformedLines) {
    std::istringstream in("1,SBER,X,100000000,1,1,250.00,10,,\n1,SBER,B,100000000,1,1\n");
    const auto r = read_orderlog(in, "0.01");
    EXPECT_TRUE(r.events.empty());
    EXPECT_EQ(r.rejected_lines, (std::vector<std::size_t>{1, 2}));
}

TEST(OrderLogCsv, InvalidStepThrows) {
    std::istringstream in;
    EXPECT_THROW(read_orderlog(in, "0"), std::invalid_argument);
}

// End-to-end oracle on the synthetic fixture: exact counts are the contract.
TEST(Replay, SampleFixtureOracle) {
    std::ifstream in(OLV_TEST_DATA_DIR "/sample_orderlog.csv");
    ASSERT_TRUE(in);
    const auto parsed = read_orderlog(in, "0.01");
    EXPECT_EQ(parsed.events.size(), 10u);
    EXPECT_EQ(parsed.rejected_lines, (std::vector<std::size_t>{12}));  // 160.005 is off-grid

    const auto stats = replay(parsed.events);
    ASSERT_EQ(stats.size(), 2u);

    BookStats sber;
    sber.events = 9;
    sber.passed = 6;
    sber.repaired = 1;
    sber.quarantined = 1;
    sber.rejected = 1;
    sber.crossed = 2;
    sber.overfills = 1;
    EXPECT_EQ(stats.at("SBER"), sber);

    BookStats gazp;
    gazp.events = 1;
    gazp.passed = 1;
    EXPECT_EQ(stats.at("GAZP"), gazp);
}

TEST(StreamingCsv, CountsEveryPhysicalLineAndPreservesAcceptedOrder) {
    std::istringstream input(
        "\xEF\xBB\xBFNO,SECCODE,BUYSELL,TIME,ORDERNO,ACTION,PRICE,VOLUME,TRADENO,TRADEPRICE\r\n"
        "# example\r\n\r\n"
        "5,ABC,B,95959999,7,1,1.05,4,,\n"
        "6,ABC,B,100000000,7,2,1.05,1,19,1.003\n"
        "28,ABC,B,100000000,7,2,1.05,1,19,1.05\n"
        "28,ABC,B,100000001,7,0,1.05,3,,\n"
        "20,ABC,B,100000001,7,0,1.05,3,,\n"
        "NOT_A_HEADER\n");
    std::vector<std::int64_t> numbers;
    std::vector<std::string> errors;
    std::vector<std::size_t> error_lines;
    const auto counts = stream_orderlog(input, "0.01", [&](auto, const Event& e) {
        numbers.push_back(e.no);
    }, [&](std::size_t line, std::string_view code, std::string_view raw) {
        errors.emplace_back(code);
        error_lines.push_back(line);
        EXPECT_FALSE(raw.empty());
    });
    EXPECT_EQ(counts.lines, 9u);
    EXPECT_EQ(counts.headers, 1u);
    EXPECT_EQ(counts.comments, 1u);
    EXPECT_EQ(counts.blank, 1u);
    EXPECT_EQ(counts.parsed, 2u);
    EXPECT_EQ(counts.rejected, 4u);
    EXPECT_EQ(numbers, (std::vector<std::int64_t>{5, 28}));
    EXPECT_EQ(errors, (std::vector<std::string>{"off_grid_tradeprice", "out_of_order_no",
                                                "out_of_order_no", "column_count"}));
    EXPECT_EQ(error_lines, (std::vector<std::size_t>{5, 7, 8, 9}));
}

TEST(StreamingCsv, AppliesInstrumentMetadataInExactTicks) {
    std::istringstream metadata(
        "SECCODE,BOARD,DATE,PRICE_STEP,VOLUME_UNIT\r\n"
        "A,TQBR,2024-02-29,0.01,shares\nB,TQBR,2024-02-29,0.05,lots\n");
    const auto instruments = read_instruments(metadata);
    std::istringstream input(
        "1,A,B,100000000,1,1,1.20,1,,\n"
        "2,B,S,100000000,2,1,1.20,5,,\n"
        "4,B,S,100000000,3,1,1.21,5,,\n"
        "5,C,S,100000000,3,1,1.20,5,,\n");
    std::vector<std::int64_t> ticks;
    std::vector<std::string> errors;
    stream_orderlog(input, instruments, [&](auto, const Event& e) {
        ticks.push_back(e.price_ticks);
    }, [&](auto, std::string_view code, auto) { errors.emplace_back(code); });
    EXPECT_EQ(ticks, (std::vector<std::int64_t>{120, 24}));
    EXPECT_EQ(errors, (std::vector<std::string>{"off_grid_price", "unknown_instrument"}));
}

TEST(StreamingCsv, DistinguishesSyntacticErrorsFromBookRules) {
    std::istringstream input(
        "1,A,B,100000000,1,1,0,0,,\n"
        "2,A,B,100000000,1,2,0,1,,1.01\n"
        "3,A,B,100000000,1,2,0,1,14,0\n"
        "4,A,B,100000000,1,0,0,1,14,1.01\n"
        "5,A,B,100000000,0,1,0,1,,\n"
        "6,A,B,100000000,1,1,0,9223372036854775808,,\n");
    std::vector<std::string> errors;
    const auto counts = stream_orderlog(input, "0.01", [](auto, const Event& e) {
        EXPECT_EQ(e.volume, 0);
        EXPECT_EQ(e.price_ticks, 0);
    }, [&](auto, std::string_view code, auto) { errors.emplace_back(code); });
    EXPECT_EQ(counts.parsed, 1u);
    EXPECT_EQ(errors, (std::vector<std::string>{"invalid_tradeno", "invalid_tradeprice",
                         "unexpected_trade_fields", "invalid_orderno", "invalid_volume"}));
}

TEST(InstrumentMetadata, RejectsInvalidAndAmbiguousDictionaries) {
    const std::string header = "SECCODE,BOARD,DATE,PRICE_STEP,VOLUME_UNIT\n";
    for (const std::string row : {"A,TQBR,2025-02-29,0.01,lots",
                                  "A,TQBR,2024-01-30,0,lots",
                                  "A,TQBR,2024-01-30,0.10,unknown",
                                  "A,TQBR,2024-01-30,0.10,lots\nA,TQBR,2024-01-30,0.01,lots",
                                  "A,TQBR,2024-01-30,0.10,lots\nB,TQBR,2024-01-31,0.01,lots",
                                  "A,TQBR,2024-01-30,0.10,lots\nB,EQBR,2024-01-30,0.01,lots"}) {
        std::istringstream in(header + row);
        EXPECT_THROW(read_instruments(in), std::invalid_argument) << row;
    }
    std::istringstream empty(header);
    EXPECT_THROW(read_instruments(empty), std::invalid_argument);
}

TEST(StreamingCsv, FailsOnBrokenInput) {
    std::istringstream in;
    in.setstate(std::ios::badbit);
    EXPECT_THROW(read_orderlog(in, "0.01"), std::runtime_error);
}
