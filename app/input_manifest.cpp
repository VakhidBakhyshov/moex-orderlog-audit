#include "input_manifest.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <streambuf>
#include <string_view>
#include <utility>

namespace olv {
namespace {

// SHA-256 compression, padding and initial values are specified in FIPS 180-4, sections 5–6.
using Word = std::uint32_t;
using Byte = std::uint8_t;
constexpr std::array<Word, 64> kRound = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
    0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
    0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
    0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
    0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
    0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2,
};

class Sha256 {
public:
    void update(std::span<const Byte> input) {
        if (input.size() > std::numeric_limits<std::uint64_t>::max() / 8 - size_) {
            throw std::length_error("input exceeds the SHA-256 message length limit");
        }
        auto used = static_cast<std::size_t>(size_ % block_.size());
        size_ += input.size();
        while (!input.empty()) {
            const auto part = std::min(input.size(), block_.size() - used);
            std::memcpy(block_.data() + used, input.data(), part);
            used += part;
            input = input.subspan(part);
            if (used == block_.size()) {
                compress();
                used = 0;
            }
        }
    }

    std::string finish() {
        const auto used = static_cast<std::size_t>(size_ % block_.size());
        block_[used] = 0x80;
        std::fill(block_.begin() + used + 1, block_.end(), 0);
        if (used >= 56) {
            compress();
            block_.fill(0);
        }
        const auto bits = size_ * 8;
        for (unsigned i = 0; i < 8; ++i) {
            block_[63 - i] = static_cast<Byte>(bits >> (i * 8));
        }
        compress();
        constexpr std::string_view hex = "0123456789abcdef";
        std::string result;
        result.reserve(64);
        for (const Word word : state_) {
            for (int shift = 28; shift >= 0; shift -= 4) {
                result += hex[(word >> shift) & 15];
            }
        }
        return result;
    }

private:
    void compress() {
        std::array<Word, 64> message;
        for (unsigned i = 0; i < 16; ++i) {
            const auto* p = block_.data() + 4 * i;
            message[i] = (Word{p[0]} << 24) | (Word{p[1]} << 16) | (Word{p[2]} << 8) | p[3];
        }
        for (unsigned i = 16; i < 64; ++i) {
            const Word x = message[i - 15], y = message[i - 2];
            const Word s0 = std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3);
            const Word s1 = std::rotr(y, 17) ^ std::rotr(y, 19) ^ (y >> 10);
            message[i] = message[i - 16] + s0 + message[i - 7] + s1;
        }
        auto [a, b, c, d, e, f, g, h] = state_;
        for (unsigned i = 0; i < 64; ++i) {
            const Word sig1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
            const Word choose = (e & f) ^ (~e & g);
            const Word t1 = h + sig1 + choose + kRound[i] + message[i];
            const Word sig0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
            const Word majority = (a & b) ^ (a & c) ^ (b & c);
            const Word t2 = sig0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        const std::array working{a, b, c, d, e, f, g, h};
        for (std::size_t i = 0; i < state_.size(); ++i) state_[i] += working[i];
    }

    std::array<Word, 8> state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                               0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<Byte, 64> block_{};
    std::uint64_t size_ = 0;
};

}  // namespace

InputManifest read_input_manifest(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::invalid_argument("cannot open input manifest " + path.string());
    InputManifest manifest;
    std::string line;
    bool saw_rows = false;
    while (std::getline(in, line)) {
        if (line.ends_with('\r')) line.pop_back();
        if (line.starts_with("sha256=") && manifest.sha256.empty()) {
            auto digest = line.substr(7);
            constexpr auto digits = "abcdefABCDEF0123456789";
            if (digest.size() != 64 || digest.find_first_not_of(digits) != std::string::npos) {
                throw std::invalid_argument("manifest sha256 must contain exactly 64 hex digits");
            }
            for (char& digit : digest) {
                if (digit >= 'A' && digit <= 'F') digit += 'a' - 'A';
            }
            manifest.sha256 = std::move(digest);
        } else if (line.starts_with("data_rows=") && !saw_rows) {
            const auto end = line.data() + line.size();
            const auto [rest, ec] = std::from_chars(line.data() + 10, end, manifest.data_rows);
            if (ec != std::errc{} || rest != end) {
                throw std::invalid_argument("manifest data_rows must be an unsigned integer");
            }
            saw_rows = true;
        } else {
            throw std::invalid_argument("unknown or repeated input manifest field");
        }
    }
    if (in.bad() || !in.eof()) throw std::runtime_error("input manifest read failed");
    if (manifest.sha256.empty() || !saw_rows) {
        throw std::invalid_argument("input manifest requires sha256 and data_rows");
    }
    return manifest;
}

class VerifiedInput::Buffer : public std::streambuf {
public:
    explicit Buffer(std::istream& source) : source_(source) {}

    std::string digest() const {
        auto copy = hash_;
        return copy.finish();
    }

protected:
    int_type underflow() override {
        if (source_.bad() || (source_.fail() && !source_.eof())) {
            throw std::runtime_error("source read failed");
        }
        if (source_.eof()) return traits_type::eof();
        source_.read(bytes_.data(), bytes_.size());
        if (source_.bad() || (source_.fail() && !source_.eof())) {
            throw std::runtime_error("source read failed");
        }
        const auto count = static_cast<std::size_t>(source_.gcount());
        if (count == 0) return traits_type::eof();
        hash_.update({reinterpret_cast<const Byte*>(bytes_.data()), count});
        setg(bytes_.data(), bytes_.data(), bytes_.data() + count);
        return traits_type::to_int_type(*gptr());
    }

private:
    std::istream& source_;
    std::array<char, 32 * 1024> bytes_;
    Sha256 hash_;
};

VerifiedInput::VerifiedInput(std::istream& source)
    : std::istream(nullptr), buffer_(std::make_unique<Buffer>(source)) {
    rdbuf(buffer_.get());
    exceptions(std::ios::badbit);
}

VerifiedInput::~VerifiedInput() = default;

void VerifiedInput::verify(const InputManifest& manifest, std::uint64_t data_rows) const {
    if (bad() || !eof()) throw std::runtime_error("input manifest verification requires clean EOF");
    if (data_rows != manifest.data_rows) {
        throw std::runtime_error("input manifest data_rows mismatch: expected " +
            std::to_string(manifest.data_rows) + ", observed " + std::to_string(data_rows));
    }
    const auto actual = buffer_->digest();
    if (actual != manifest.sha256) {
        throw std::runtime_error("input manifest SHA-256 mismatch: expected " + manifest.sha256 +
                                 ", observed " + actual);
    }
}

}  // namespace olv
