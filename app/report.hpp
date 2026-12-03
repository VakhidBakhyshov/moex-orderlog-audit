#pragma once

#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>

#include "input_manifest.hpp"
#include "olv/order_book.hpp"
#include "olv/orderlog_csv.hpp"

namespace olv {

using Books = std::map<std::string, OrderBook>;

/// Streams the two ledgers to a sibling staging directory and publishes a complete run by rename.
class Report {
public:
    Report(const std::filesystem::path& destination, bool has_boundaries);
    ~Report();
    Report(const Report&) = delete;
    Report& operator=(const Report&) = delete;
    void parsed(std::size_t line, const Event& event, RuleResult result, const OrderBook& book);
    void invalid(std::size_t line, std::string_view reason, std::string_view raw);
    void group_end(std::size_t line, const Event& event, const OrderBook& book);
    /// Completes and flushes every staged output before the caller prints its summary.
    void finish(const ParseCounts& counts, const Books& books, std::string_view source,
                const InstrumentMap& instruments, std::string_view default_step,
                const InputManifest* verified_manifest);
    /// Exposes the completed report once every output, including stdout, succeeded.
    void publish();

private:
    std::filesystem::path destination_;
    std::filesystem::path staging_;
    std::ofstream events_;
    std::ofstream quotes_;
    std::ofstream groups_;
    std::uint64_t group_count_ = 0;
    std::uint64_t crossed_groups_ = 0;
    std::map<std::string, std::uint64_t> errors_;
    std::map<std::string_view, std::uint64_t> flags_;
};

}  // namespace olv
