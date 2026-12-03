#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include "olv/types.hpp"

namespace olv {

/// Streaming join with authoritative group endpoints, sorted by the market's record number.
class Boundaries {
public:
    explicit Boundaries(const std::filesystem::path& path);
    bool consume(const Event& event);
    void finish() const;

private:
    void advance();
    std::ifstream input_;
    std::string instrument_;
    std::int64_t end_no_ = 0;
    bool available_ = false;
};

}  // namespace olv
