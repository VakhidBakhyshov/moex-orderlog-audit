/// @file orderlog_csv.hpp
/// @brief Stream readers for MOEX Full Orders Log type A and instrument metadata.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <istream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "olv/types.hpp"

namespace olv {

/// Instrument metadata for one trading date and board. Price step is an exact decimal.
struct InstrumentInfo {
    std::string seccode;
    std::string board;
    std::string date;
    std::string price_step;
    std::string volume_unit;
};

/// One unambiguous entry per instrument in the input file.
using InstrumentMap = std::map<std::string, InstrumentInfo>;

/// Reads SECCODE,BOARD,DATE,PRICE_STEP,VOLUME_UNIT. Requires one date and board.
/// Units are shares, lots, contracts or source_units. Throws on an invalid dictionary.
InstrumentMap read_instruments(std::istream& in);

/// Accounting identity: lines = headers + comments + blank + parsed + rejected.
struct ParseCounts {
    std::uint64_t lines = 0;
    std::uint64_t headers = 0;
    std::uint64_t comments = 0;
    std::uint64_t blank = 0;
    std::uint64_t parsed = 0;
    std::uint64_t rejected = 0;
};

/// Called synchronously for each accepted row, passing its 1-based physical line.
using EventHandler = std::function<void(std::size_t line, const Event& event)>;

/// Called for each malformed row with a stable code and row text (without CRLF).
/// References passed to callbacks are valid only for the duration of the call.
using ErrorHandler =
    std::function<void(std::size_t line, std::string_view code, std::string_view raw)>;

/// Streams a single-day, single-board file using a per-instrument price grid.
/// Physical order is preserved. NO must increase across accepted rows, gaps are allowed.
ParseCounts stream_orderlog(std::istream& in, const InstrumentMap& instruments,
                            const EventHandler& on_event, const ErrorHandler& on_error);

/// Streams a file with one explicitly supplied price step for every instrument.
ParseCounts stream_orderlog(std::istream& in, std::string_view price_step,
                            const EventHandler& on_event, const ErrorHandler& on_error);

/// Parsed file: valid events plus 1-based line numbers that failed to parse.
struct ParseResult {
    std::vector<Event> events;
    std::vector<std::size_t> rejected_lines;
};

/// Collects the streaming reader's results for callers working with small files.
ParseResult read_orderlog(std::istream& in, std::string_view price_step);

}  // namespace olv
