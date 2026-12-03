// Compare the same two-sided price updates, after checking every quote (ADR 0001).
#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "olv/order_book.hpp"
#include "olv/orderlog_csv.hpp"

namespace {

struct Update {
    std::int64_t price;
    std::int64_t volume;
    olv::Side side;
    bool add;
};

template <typename Levels>
struct Quotes {
    Levels bids{olv::Side::Buy};
    Levels asks{olv::Side::Sell};

    void update(const Update& op) {
        auto& side = op.side == olv::Side::Buy ? bids : asks;
        if (op.add) {
            if (!side.add(op.price, op.volume)) throw std::logic_error("invalid trace update");
        } else {
            side.remove(op.price, op.volume);
        }
    }
};

struct Trace {
    std::vector<Update> updates;
    std::size_t events = 0;
    std::size_t peak_bids = 0;
    std::size_t peak_asks = 0;
};

// This differential check runs outside the timing loop. Market orders and rejected
// events still get checked even though they produce no timed price-level update.
struct TraceBuilder {
    Trace trace;
    olv::OrderBook reference;
    Quotes<olv::MapLevels> map;
    Quotes<olv::VectorLevels> vector;

    void accept(const olv::Event& e) {
        ++trace.events;
        const auto result = reference.apply(e);
        if (result.applied_volume && e.price_ticks > 0) {
            const Update op{e.price_ticks, result.applied_volume, e.side,
                            e.action == olv::Action::Add};
            map.update(op);
            vector.update(op);
            trace.updates.push_back(op);
        }
        if (map.bids.best() != reference.best_bid() || map.asks.best() != reference.best_ask() ||
            map.bids.best() != vector.bids.best() || map.asks.best() != vector.asks.best() ||
            map.bids.depth() != vector.bids.depth() || map.asks.depth() != vector.asks.depth()) {
            throw std::logic_error("quote or depth mismatch at event " +
                                   std::to_string(trace.events));
        }
        trace.peak_bids = std::max(trace.peak_bids, map.bids.depth());
        trace.peak_asks = std::max(trace.peak_asks, map.asks.depth());
    }
};

std::vector<olv::Event> synthetic_events(std::size_t depth) {
    std::mt19937_64 rng(42);
    std::vector<olv::Event> events;
    std::vector<olv::Event> live;
    events.reserve(100'000);
    std::int64_t next_id = 1;

    // Each slot can quote at either of two neighbouring ticks. Repricing a slot
    // removes an existing level and inserts a new level without emptying the book.
    for (const auto side : {olv::Side::Buy, olv::Side::Sell}) {
        for (std::size_t i = 0; i < depth; ++i) {
            olv::Event order;
            order.seccode = "BENCH";
            order.side = side;
            order.action = olv::Action::Add;
            order.order_no = next_id++;
            const auto offset = 2 * static_cast<std::int64_t>(i) + 1;
            order.price_ticks = 100'000 + (side == olv::Side::Buy ? -offset : offset);
            order.volume = 1 + static_cast<std::int64_t>(rng() % 100);
            events.push_back(order);
            live.push_back(order);
        }
    }

    while (events.size() < 100'000) {
        const auto side_offset = rng() % 2 * depth;
        const auto range = rng() % 2 ? std::min(depth, std::size_t{8}) : depth;
        auto& order = live[side_offset + rng() % range];
        order.action = rng() % 3 ? olv::Action::Cancel : olv::Action::Fill;
        events.push_back(order);
        order.action = olv::Action::Add;
        order.order_no = next_id++;
        // Toggle distance from the midpoint (1 <-> 2, 3 <-> 4, ...).
        const auto outward = order.side == olv::Side::Buy ? -1 : 1;
        order.price_ticks += order.price_ticks % 2 ? outward : -outward;
        order.volume = 1 + static_cast<std::int64_t>(rng() % 100);
        events.push_back(order);
    }
    return events;
}

template <typename Levels>
void measure_levels(benchmark::State& state, const Trace& trace) {
    for (auto _ : state) {
        Quotes<Levels> quotes;
        for (const auto& op : trace.updates) {
            quotes.update(op);
            auto bid = quotes.bids.best();
            auto ask = quotes.asks.best();
            benchmark::DoNotOptimize(bid);
            benchmark::DoNotOptimize(ask);
        }
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(trace.updates.size()));
}

void register_trace(const std::string& name, const Trace& trace) {
    if (trace.updates.empty()) throw std::runtime_error("no price-level updates in " + name);
    std::cerr << name << ": events=" << trace.events << ", level_updates=" << trace.updates.size()
              << ", peak_bid_depth=" << trace.peak_bids << ", peak_ask_depth=" << trace.peak_asks
              << '\n';
    benchmark::RegisterBenchmark("PriceLevels/Map/" + name, [&trace](benchmark::State& state) {
        measure_levels<olv::MapLevels>(state, trace);
    });
    benchmark::RegisterBenchmark("PriceLevels/Vector/" + name, [&trace](benchmark::State& state) {
        measure_levels<olv::VectorLevels>(state, trace);
    });
}

Trace load_orderlog(const char* path, const char* step) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error(std::string("cannot read ") + path);
    std::string instrument;
    TraceBuilder builder;
    olv::stream_orderlog(input, step, [&](std::size_t, const olv::Event& e) {
        if (instrument.empty()) instrument = e.seccode;
        if (e.seccode != instrument) throw std::runtime_error("benchmark needs a single ticker");
        builder.accept(e);
    }, [](std::size_t line, std::string_view code, std::string_view) {
        throw std::runtime_error("invalid benchmark input at line " + std::to_string(line) +
                                 ": " + std::string(code));
    });
    return std::move(builder.trace);
}

}  // namespace

int main(int argc, char** argv) {
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    try {
        std::deque<Trace> synthetic;  // registered benchmarks retain references to these traces
        std::vector<olv::Event> replay_events;
        for (const std::size_t depth : {16, 128, 1024}) {
            auto events = synthetic_events(depth);
            TraceBuilder builder;
            for (const auto& event : events) builder.accept(event);
            synthetic.push_back(std::move(builder.trace));
            register_trace("depth_" + std::to_string(depth), synthetic.back());
            if (depth == 128) replay_events = std::move(events);
        }
        benchmark::RegisterBenchmark("OrderBook/Replay/depth_128", [&](benchmark::State& state) {
            for (auto _ : state) {
                olv::OrderBook book;
                for (const auto& e : replay_events) {
                    auto result = book.apply(e);
                    benchmark::DoNotOptimize(result);
                }
            }
            state.SetItemsProcessed(state.iterations() *
                                    static_cast<std::int64_t>(replay_events.size()));
        });

        Trace real;
        if (const char* path = std::getenv("OLV_BENCH_CSV")) {
            const char* step = std::getenv("OLV_BENCH_STEP");
            if (!step || !*step) throw std::runtime_error("set OLV_BENCH_STEP for the real file");
            real = load_orderlog(path, step);
            register_trace("real", real);
        }
        benchmark::RunSpecifiedBenchmarks();
        benchmark::Shutdown();
    } catch (const std::exception& e) {
        std::cerr << "benchmark: " << e.what() << '\n';
        return 1;
    }
}
