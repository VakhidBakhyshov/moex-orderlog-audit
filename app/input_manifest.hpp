#pragma once

#include <cstdint>
#include <filesystem>
#include <istream>
#include <memory>
#include <string>

namespace olv {

/// Expected identity of the complete original input, including its line terminators.
struct InputManifest {
    std::string sha256;
    std::uint64_t data_rows = 0;
};

/// Reads two required keys: sha256 (hex digest) and data_rows (unsigned decimal).
InputManifest read_input_manifest(const std::filesystem::path& path);

/// Forwards original bytes from any input stream, hashing them before CSV normalization.
class VerifiedInput final : public std::istream {
public:
    explicit VerifiedInput(std::istream& source);
    ~VerifiedInput() override;

    /// After parsing to EOF, compare both the raw digest and the classified data-row count.
    void verify(const InputManifest& manifest, std::uint64_t data_rows) const;

private:
    class Buffer;
    std::unique_ptr<Buffer> buffer_;
};

}  // namespace olv
