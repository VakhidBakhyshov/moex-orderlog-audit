#include "olv/orderlog_csv.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <utility>

#include "olv/normalize.hpp"

namespace olv {
namespace {

constexpr std::string_view kOrderLogHeader =
    "NO,SECCODE,BUYSELL,TIME,ORDERNO,ACTION,PRICE,VOLUME,TRADENO,TRADEPRICE";
constexpr std::string_view kInstrumentHeader = "SECCODE,BOARD,DATE,PRICE_STEP,VOLUME_UNIT";
using Steps = std::map<std::string, std::int64_t, std::less<>>;

// MOEX type A uses simple unquoted scalar fields. Splitting into a fixed-size array
// keeps trailing empty trade fields and avoids a per-row temporary vector.
template <std::size_t N>
bool split_fields(std::string_view row, std::array<std::string_view, N>& fields) {
    for (std::size_t i = 0; i + 1 < N; ++i) {
        const auto comma = row.find(',');
        if (comma == std::string_view::npos) return false;
        fields[i] = row.substr(0, comma);
        row.remove_prefix(comma + 1);
    }
    fields.back() = row;
    return row.find(',') == std::string_view::npos;
}

std::string_view row_text(const std::string& line, std::size_t number) {
    std::string_view row(line);
    if (number == 1 && row.starts_with("\xEF\xBB\xBF")) row.remove_prefix(3);
    if (row.ends_with('\r')) row.remove_suffix(1);
    return row;
}

std::optional<std::int64_t> integer(std::string_view s) {
    if (s.empty()) return std::nullopt;
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (error != std::errc{} || end != s.data() + s.size()) return std::nullopt;
    return value;
}

bool valid_id(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               c == '.' || c == '_' || c == '-';
    });
}

bool valid_date(std::string_view date) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') return false;
    const auto y = integer(date.substr(0, 4));
    const auto m = integer(date.substr(5, 2));
    const auto d = integer(date.substr(8, 2));
    if (!y || *y <= 0 || !m || *m <= 0 || !d || *d <= 0) return false;
    const std::chrono::year_month_day day{std::chrono::year(static_cast<int>(*y)),
        std::chrono::month(static_cast<unsigned>(*m)), std::chrono::day(static_cast<unsigned>(*d))};
    return day.ok();
}

bool valid_unit(std::string_view unit) {
    return unit == "shares" || unit == "lots" || unit == "contracts" || unit == "source_units";
}

std::int64_t checked_step(std::string_view text) {
    const auto step = parse_fixed(text);
    if (!step || *step <= 0) throw std::invalid_argument("invalid price step");
    return *step;
}

std::string_view metadata_error(const InstrumentInfo& item) {
    if (!valid_id(item.seccode)) return "invalid SECCODE";
    if (!valid_id(item.board)) return "invalid BOARD";
    if (!valid_date(item.date)) return "invalid DATE";
    const auto step = parse_fixed(item.price_step);
    if (!step || *step <= 0) return "invalid PRICE_STEP";
    if (!valid_unit(item.volume_unit)) return "invalid VOLUME_UNIT";
    return {};
}

void check_read(std::istream& in) {
    if (in.bad() || !in.eof()) throw std::runtime_error("input stream read failed");
}

std::string_view parse_event(const std::array<std::string_view, 10>& f, std::int64_t step,
                             std::int64_t last_no, Event& e) {
    const auto no = integer(f[0]);
    if (!no || *no <= 0) return "invalid_no";
    if (*no <= last_no) return "out_of_order_no";
    if (!valid_id(f[1])) return "invalid_seccode";
    if (f[2] != "B" && f[2] != "S") return "invalid_side";
    const auto time = time_to_ns(f[3]);
    if (!time) return "invalid_time";
    const auto order_no = integer(f[4]);
    if (!order_no || *order_no <= 0) return "invalid_orderno";
    const auto action = integer(f[5]);
    if (!action || *action < 0 || *action > 2) return "invalid_action";
    const auto price = parse_fixed(f[6]);
    if (!price) return "invalid_price";
    if (*price % step != 0) return "off_grid_price";
    const auto volume = integer(f[7]);
    if (!volume) return "invalid_volume";
    // A numeric non-positive VOLUME is a book rule, distinct from a malformed field.
    e.no = *no;
    e.seccode = f[1];
    e.side = f[2] == "B" ? Side::Buy : Side::Sell;
    e.time_ns = *time;
    e.order_no = *order_no;
    e.action = static_cast<Action>(*action);
    e.price_ticks = *price / step;
    e.volume = *volume;

    if (e.action == Action::Fill) {
        const auto trade = integer(f[8]);
        if (!trade || *trade <= 0) return "invalid_tradeno";
        const auto trade_price = parse_fixed(f[9]);
        if (!trade_price || *trade_price <= 0) return "invalid_tradeprice";
        if (*trade_price % step != 0) return "off_grid_tradeprice";
        e.trade_no = *trade;
        e.trade_price_ticks = *trade_price / step;
    } else if (!f[8].empty() || !f[9].empty()) {
        return "unexpected_trade_fields";
    }
    return {};
}

ParseCounts stream_rows(std::istream& in, const Steps& steps, std::int64_t default_step,
                        const EventHandler& on_event, const ErrorHandler& on_error) {
    std::int64_t last_no = 0;
    ParseCounts counts;
    std::string buffer;
    while (std::getline(in, buffer)) {
        const auto number = ++counts.lines;
        const auto row = row_text(buffer, number);
        if (row.empty()) {
            ++counts.blank;
        } else if (row.front() == '#') {
            ++counts.comments;
        } else if (row == kOrderLogHeader) {
            ++counts.headers;
        } else {
            std::array<std::string_view, 10> fields;
            Event e;
            std::string_view error;
            if (!split_fields(row, fields)) {
                error = "column_count";
            } else {
                auto step = default_step;
                if (!step) {
                    const auto it = steps.find(fields[1]);
                    if (it != steps.end()) step = it->second;
                }
                error = step ? parse_event(fields, step, last_no, e) : "unknown_instrument";
            }
            if (error.empty()) {
                on_event(number, e);
                last_no = e.no;
                ++counts.parsed;
            } else {
                on_error(number, error, row);
                ++counts.rejected;
            }
        }
    }
    check_read(in);
    return counts;
}

}  // namespace

InstrumentMap read_instruments(std::istream& in) {
    InstrumentMap items;
    std::string buffer;
    bool header = false;
    std::size_t line = 0;
    while (std::getline(in, buffer)) {
        const auto row = row_text(buffer, ++line);
        if (row.empty() || row.front() == '#') continue;
        const std::string prefix = "instrument metadata line " + std::to_string(line) + ": ";
        if (!header) {
            if (row != kInstrumentHeader) throw std::invalid_argument(prefix + "invalid header");
            header = true;
            continue;
        }
        std::array<std::string_view, 5> f;
        if (!split_fields(row, f)) throw std::invalid_argument(prefix + "expected 5 columns");
        InstrumentInfo item{std::string(f[0]), std::string(f[1]), std::string(f[2]),
                            std::string(f[3]), std::string(f[4])};
        const auto error = metadata_error(item);
        if (!error.empty()) throw std::invalid_argument(prefix + std::string(error));
        if (!items.empty() && (items.begin()->second.date != item.date ||
                               items.begin()->second.board != item.board)) {
            throw std::invalid_argument(prefix + "mixed dates or boards");
        }
        if (!items.try_emplace(std::string(f[0]), std::move(item)).second) {
            throw std::invalid_argument(prefix + "duplicate SECCODE");
        }
    }
    check_read(in);
    if (items.empty()) throw std::invalid_argument("empty instrument dictionary");
    return items;
}

ParseCounts stream_orderlog(std::istream& in, const InstrumentMap& instruments,
                            const EventHandler& on_event, const ErrorHandler& on_error) {
    if (instruments.empty()) throw std::invalid_argument("empty instrument dictionary");
    const auto& first = instruments.begin()->second;
    Steps steps;
    for (const auto& [code, item] : instruments) {
        if (code != item.seccode || !metadata_error(item).empty() ||
            item.date != first.date || item.board != first.board) {
            throw std::invalid_argument("invalid instrument metadata for " + code);
        }
        steps.emplace(code, checked_step(item.price_step));
    }
    return stream_rows(in, steps, 0, on_event, on_error);
}

ParseCounts stream_orderlog(std::istream& in, std::string_view price_step,
                            const EventHandler& on_event, const ErrorHandler& on_error) {
    return stream_rows(in, {}, checked_step(price_step), on_event, on_error);
}

ParseResult read_orderlog(std::istream& in, std::string_view price_step) {
    ParseResult result;
    stream_orderlog(in, price_step,
                    [&](std::size_t, const Event& e) { result.events.push_back(e); },
                    [&](std::size_t n, auto, auto) { result.rejected_lines.push_back(n); });
    return result;
}

}  // namespace olv
