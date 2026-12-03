#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "olv/normalize.hpp"
#include "boundaries.hpp"
#include "input_manifest.hpp"
#include "input_stream.hpp"
#include "report.hpp"

namespace {
constexpr std::string_view usage =
    "usage: olv <orderlog.csv | -> [price_step | --step N | --instruments FILE]"
    " [--out NEW_DIR] [--source-id ID] [--boundaries FILE] [--manifest FILE]\n";

struct Options {
    std::string input, metadata, output, source, boundaries, manifest;
    std::string step = "0.01";
};

Options parse_options(int argc, char** argv) {
    Options opts;
    if (argc < 2) throw std::invalid_argument("missing input");
    opts.input = argv[1];
    if (opts.input.empty() || opts.input.starts_with("--")) {
        throw std::invalid_argument("expected an input path or -");
    }
    bool explicit_step = false;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (i == 2 && !arg.starts_with("--")) {
            opts.step = arg;
            explicit_step = true;
            continue;
        }
        if (i + 1 == argc || std::string_view(argv[i+1]).starts_with("--")) {
            throw std::invalid_argument("missing value for " + arg);
        }
        const std::string value = argv[++i];
        if (value.empty()) throw std::invalid_argument("empty value for " + arg);
        if (arg == "--out" && opts.output.empty()) opts.output = value;
        else if (arg == "--instruments" && opts.metadata.empty()) opts.metadata = value;
        else if (arg == "--source-id" && opts.source.empty()) opts.source = value;
        else if (arg == "--boundaries" && opts.boundaries.empty()) opts.boundaries = value;
        else if (arg == "--manifest" && opts.manifest.empty()) opts.manifest = value;
        else if (arg == "--step" && !explicit_step) {
            opts.step = value;
            explicit_step = true;
        } else throw std::invalid_argument("unknown or repeated option: " + arg);
    }
    if (explicit_step && !opts.metadata.empty()) {
        throw std::invalid_argument("choose --step or --instruments");
    }
    if (!opts.boundaries.empty() && opts.output.empty()) {
        throw std::invalid_argument("--boundaries requires --out");
    }
    if (olv::parse_fixed(opts.step).value_or(0) <= 0) {
        throw std::invalid_argument("price step must be positive with at most 8 decimal places");
    }
    if (opts.source.empty()) {
        opts.source = opts.input == "-" ? "stdin" : std::filesystem::path(opts.input).filename().string();
    }
    return opts;
}

void flush_stdout() {
    if (!std::cout.flush()) throw std::runtime_error("cannot write stdout");
}

void summary(const olv::ParseCounts& c, const olv::Books& books) {
    std::cout << "parsed events: " << c.parsed << ", unparsable lines: " << c.rejected << "\n\n"
              << std::left << std::setw(10) << "SECCODE" << std::right << std::setw(10) << "events"
              << std::setw(8) << "pass" << std::setw(8) << "repair" << std::setw(12) << "quarantine"
              << std::setw(8) << "reject" << std::setw(9) << "crossed" << std::setw(11) << "overfills" << '\n';
    for (const auto& [code, book] : books) {
        const auto& s = book.stats();
        std::cout << std::left << std::setw(10) << code << std::right << std::setw(10) << s.events
                  << std::setw(8) << s.passed << std::setw(8) << s.repaired << std::setw(12)
                  << s.quarantined << std::setw(8) << s.rejected << std::setw(9) << s.crossed
                  << std::setw(11) << s.overfills << '\n';
    }
}

void run(const Options& opts) {
    olv::InstrumentMap instruments;
    if (!opts.metadata.empty()) {
        std::ifstream config(opts.metadata);
        if (!config) throw std::runtime_error("cannot open " + opts.metadata);
        instruments = olv::read_instruments(config);
    }
    std::optional<olv::InputManifest> manifest;
    if (!opts.manifest.empty()) manifest = olv::read_input_manifest(opts.manifest);
    olv::InputBuffer input_buffer(opts.input);
    std::istream input(&input_buffer);
    input.exceptions(std::ios::badbit);
    std::optional<olv::VerifiedInput> verified;
    if (manifest) verified.emplace(input);
    std::istream& in = verified ? static_cast<std::istream&>(*verified) : input;
    olv::Books books;
    std::optional<olv::Boundaries> boundaries;
    if (!opts.boundaries.empty()) boundaries.emplace(opts.boundaries);
    std::optional<olv::Report> report;
    if (!opts.output.empty()) report.emplace(opts.output, boundaries.has_value());
    auto on_event = [&](std::size_t line, const olv::Event& e) {
        auto& book = books[e.seccode];
        const auto result = book.apply(e);
        if (report) report->parsed(line, e, result, book);
        if (boundaries && boundaries->consume(e)) report->group_end(line, e, book);
    };
    auto on_error = [&](std::size_t line, std::string_view code, std::string_view raw) {
        if (report) report->invalid(line, code, raw);
    };
    const auto counts = opts.metadata.empty()
        ? olv::stream_orderlog(in, opts.step, on_event, on_error)
        : olv::stream_orderlog(in, instruments, on_event, on_error);
    if (in.bad() || (in.fail() && !in.eof())) throw std::runtime_error("input read failed");
    if (boundaries) boundaries->finish();
    if (verified) verified->verify(*manifest, counts.parsed + counts.rejected);
    if (report) report->finish(counts, books, opts.source, instruments, opts.step,
                               manifest ? &*manifest : nullptr);
    summary(counts, books);
    flush_stdout();
    if (report) report->publish();
}
}  // namespace

int main(int argc, char** argv) {
    // Let failed writes unwind the staged report even under a file-size limit.
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGXFSZ, SIG_IGN);
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--help") {
            std::cout << usage;
            flush_stdout();
        } else if (argc == 2 && std::string_view(argv[1]) == "--version") {
            std::cout << "olv 1.1.0\n";
            flush_stdout();
        } else {
            run(parse_options(argc, argv));
        }
    } catch (const std::exception& e) {
        std::cerr << "olv: " << e.what() << '\n' << usage;
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
