#include "report.hpp"

#include <chrono>
#include <iomanip>
#include <ostream>
#include <stdexcept>
#include <system_error>

namespace olv {
namespace fs = std::filesystem;
namespace {

void write_csv(std::ostream& out, std::string_view value) {
    if (value.find_first_of(",\"\r\n") == value.npos) {
        out << value;
        return;
    }
    out.put('"');
    for (char ch : value) {
        if (ch == '"') out.put('"');
        out.put(ch);
    }
    out.put('"');
}

// UTF-8 interchange files also need a reversible representation for damaged source bytes.
bool valid_utf8(std::string_view value) {
    std::size_t i = 0;
    while (i < value.size()) {
        const auto first = static_cast<unsigned char>(value[i++]);
        if (first < 0x80) continue;
        if (first < 0xc2 || first > 0xf4) return false;
        const unsigned width = first < 0xe0 ? 2 : (first < 0xf0 ? 3 : 4);
        if (value.size() - i < width - 1) return false;
        const auto second = static_cast<unsigned char>(value[i]);
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) {
            return false;
        }
        for (unsigned n = 1; n < width; ++n) {
            if ((static_cast<unsigned char>(value[i++]) & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

std::string audit_text(std::string_view value) {
    constexpr std::string_view prefix = "hex-bytes:";
    if (valid_utf8(value) && !value.starts_with(prefix)) return std::string(value);
    constexpr char hex[] = "0123456789abcdef";
    std::string result(prefix);
    for (unsigned char ch : value) {
        result += hex[ch >> 4];
        result += hex[ch & 15];
    }
    return result;
}

void write_json(std::ostream& out, std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    out.put('"');
    for (unsigned char ch : value) {
        if (ch == '"' || ch == '\\') {
            out.put('\\');
            out.put(static_cast<char>(ch));
        } else if (ch < 32) {
            out << "\\u00" << hex[ch >> 4] << hex[ch & 15];
        } else {
            out.put(static_cast<char>(ch));
        }
    }
    out.put('"');
}

void write_counts(std::ostream& out, const auto& counts) {
    out << '{';
    bool first = true;
    for (const auto& [key, count] : counts) {
        if (!first) out << ',';
        first = false;
        write_json(out, key);
        out << ':' << count;
    }
    out << '}';
}

fs::path create_staging(const fs::path& destination) {
    if (fs::exists(destination)) {
        throw std::runtime_error("output already exists: " + destination.string());
    }
    const auto parent = destination.parent_path();
    if (!parent.empty()) fs::create_directories(parent);
    const auto seed = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 100; ++attempt) {
        auto path = parent / (destination.filename().string() + ".partial." +
                              std::to_string(seed) + "." + std::to_string(attempt));
        if (fs::create_directory(path)) return path;
    }
    throw std::runtime_error("cannot allocate report directory");
}

fs::path report_path(fs::path destination) {
    while ((destination.filename().empty() || destination.filename() == ".") &&
           destination.has_parent_path() && destination != destination.parent_path()) {
        destination = destination.parent_path();
    }
    return destination;
}

void open_output(std::ofstream& file, const fs::path& path) {
    file.exceptions(std::ios::failbit | std::ios::badbit);
    file.open(path, std::ios::binary);
}

void write_level(std::ostream& out, const std::optional<Level>& level) {
    if (level) out << level->price_ticks << ',' << level->volume;
    else out.put(',');
}

}  // namespace

Report::Report(const fs::path& destination, bool has_boundaries)
    : destination_(report_path(destination)), staging_(create_staging(destination_)) {
    try {
        open_output(events_, staging_ / "events.csv");
        open_output(quotes_, staging_ / "best_quotes.csv");
        events_ << "line,no,seccode,time_ns,order_no,side,action,price_ticks,volume,trade_no,"
                   "trade_price_ticks,outcome,flags,applied_volume,reason,raw\n";
        quotes_ << "line,no,seccode,time_ns,bid_ticks,bid_volume,ask_ticks,ask_volume\n";
        if (has_boundaries) {
            open_output(groups_, staging_ / "transaction_ends.csv");
            groups_ << "line,no,seccode,time_ns,crossed\n";
        }
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(staging_, ignored);
        throw;
    }
}

Report::~Report() {
    if (!staging_.empty()) {
        std::error_code ignored;
        fs::remove_all(staging_, ignored);
    }
}

void Report::parsed(std::size_t line, const Event& e, RuleResult result, const OrderBook& book) {
    events_ << line << ',' << e.no << ',';
    write_csv(events_, e.seccode);
    events_ << ',' << e.time_ns << ',' << e.order_no << ',' << (e.side == Side::Buy ? 'B' : 'S')
            << ',' << static_cast<int>(e.action) << ',' << e.price_ticks << ',' << e.volume << ',';
    if (e.trade_no) events_ << e.trade_no;
    events_ << ',';
    if (e.trade_price_ticks) events_ << e.trade_price_ticks;
    events_ << ',' << to_string(result.outcome) << ',';
    bool first = true;
    for (const auto& [bit, name] : kQualityFlags) {
        if ((result.flags & bit) == 0) continue;
        if (!first) events_.put('|');
        first = false;
        events_ << name;
        ++flags_[name];
    }
    events_ << ',' << result.applied_volume << ",,\n";

    quotes_ << line << ',' << e.no << ',';
    write_csv(quotes_, e.seccode);
    quotes_ << ',' << e.time_ns << ',';
    write_level(quotes_, book.best_bid());
    quotes_.put(',');
    write_level(quotes_, book.best_ask());
    quotes_.put('\n');
}

void Report::invalid(std::size_t line, std::string_view reason, std::string_view raw) {
    ++errors_[std::string(reason)];
    events_ << line << ",,,,,,,,,,,parse_error,,0,";
    write_csv(events_, reason);
    events_.put(',');
    write_csv(events_, audit_text(raw));
    events_.put('\n');
}

void Report::group_end(std::size_t line, const Event& e, const OrderBook& book) {
    const bool crossed = book.crossed();
    ++group_count_;
    if (crossed) ++crossed_groups_;
    groups_ << line << ',' << e.no << ',';
    write_csv(groups_, e.seccode);
    groups_ << ',' << e.time_ns << ',' << crossed << '\n';
}

void Report::finish(const ParseCounts& counts, const Books& books, std::string_view source,
                    const InstrumentMap& instruments, std::string_view default_step,
                    const InputManifest* verified_manifest) {
    events_.close();
    quotes_.close();
    std::ofstream json;
    open_output(json, staging_ / "quality_report.json");
    json << "{\n  \"schema_version\":1,\n  \"rules_version\":\"1.0\",\n  \"source\":";
    write_json(json, audit_text(source));
    if (verified_manifest) {
        json << ",\n  \"input_manifest\":{\"sha256\":";
        write_json(json, verified_manifest->sha256);
        json << ",\"data_rows\":" << verified_manifest->data_rows << '}';
    }
    if (groups_.is_open()) {
        groups_.close();
        json << ",\n  \"crossed_scope\":\"after_each_event_and_supplied_endpoints\","
             << "\n  \"confirmed_group_ends\":" << group_count_
             << ",\"crossed_group_ends\":" << crossed_groups_;
    } else {
        json << ",\n  \"crossed_scope\":\"after_each_event; transaction_boundary_unknown\"";
    }
    json << ",\n  \"default_price_step\":";
    if (instruments.empty()) write_json(json, default_step);
    else json << "null";
    json << ",\n  \"lines\":" << counts.lines << ",\"headers\":" << counts.headers
         << ",\"comments\":" << counts.comments << ",\"blank\":" << counts.blank
         << ",\"parsed\":" << counts.parsed << ",\"parse_errors\":" << counts.rejected
         << ",\n  \"parse_error_reasons\":";
    write_counts(json, errors_);
    json << ",\n  \"flags\":";
    write_counts(json, flags_);
    json << ",\n  \"metadata\":{";
    bool first = true;
    for (const auto& [code, instrument] : instruments) {
        if (!first) json << ',';
        first = false;
        write_json(json, code);
        json << ":{\"board\":"; write_json(json, instrument.board);
        json << ",\"date\":"; write_json(json, instrument.date);
        json << ",\"price_step\":"; write_json(json, instrument.price_step);
        json << ",\"volume_unit\":"; write_json(json, instrument.volume_unit);
        json << '}';
    }
    json << "},\n  \"instruments\":{";
    first = true;
    for (const auto& [code, book] : books) {
        if (!first) json << ',';
        first = false;
        write_json(json, code);
        const auto& s = book.stats();
        json << ":{\"events\":" << s.events << ",\"pass\":" << s.passed
             << ",\"repair\":" << s.repaired << ",\"quarantine\":" << s.quarantined
             << ",\"reject\":" << s.rejected << ",\"crossed\":" << s.crossed
             << ",\"overfills\":" << s.overfills << '}';
    }
    json << "}\n}\n";
    json.close();
}

void Report::publish() {
    fs::rename(staging_, destination_);
    staging_.clear();
}

}  // namespace olv
