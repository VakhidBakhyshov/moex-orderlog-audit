#include "boundaries.hpp"

#include <charconv>
#include <stdexcept>
#include <string_view>

namespace olv {
namespace {

void strip_cr(std::string& line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
}

}  // namespace

Boundaries::Boundaries(const std::filesystem::path& path) : input_(path) {
    if (!input_) throw std::runtime_error("cannot open boundaries " + path.string());
    std::string header;
    std::getline(input_, header);
    strip_cr(header);
    if (header != "SECCODE,END_NO") throw std::runtime_error("expected SECCODE,END_NO header");
    advance();
}

void Boundaries::advance() {
    std::string row;
    if (!std::getline(input_, row)) {
        if (input_.bad() || !input_.eof()) throw std::runtime_error("boundary read failed");
        available_ = false;
        return;
    }
    strip_cr(row);
    const auto comma = row.find(',');
    if (comma == std::string::npos || comma == 0) throw std::runtime_error("invalid boundary row");
    std::int64_t next = 0;
    const auto end = row.data() + row.size();
    const auto [ptr, error] = std::from_chars(row.data() + comma + 1, end, next);
    if (error != std::errc{} || ptr != end || next <= end_no_) {
        throw std::runtime_error("expected increasing positive END_NO");
    }
    instrument_.assign(row, 0, comma);
    end_no_ = next;
    available_ = true;
}

bool Boundaries::consume(const Event& event) {
    if (!available_ || event.no < end_no_) return false;
    if (event.no != end_no_ || instrument_ != event.seccode) {
        throw std::runtime_error("boundary has no matching event: " + std::to_string(end_no_));
    }
    advance();
    return true;
}

void Boundaries::finish() const {
    if (available_) throw std::runtime_error("unmatched boundary: " + std::to_string(end_no_));
}

}  // namespace olv
