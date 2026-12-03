#pragma once

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <streambuf>
#include <string>
#include <system_error>
#include <unistd.h>

namespace olv {

/// Sequential POSIX file or stdin reader. Only a zero-byte read denotes end-of-input.
class InputBuffer final : public std::streambuf {
public:
    explicit InputBuffer(const std::string& path) : path_(path), owns_fd_(path != "-") {
        fd_ = owns_fd_ ? ::open(path.c_str(), O_RDONLY) : STDIN_FILENO;
        if (fd_ == -1) throw std::system_error(errno, std::generic_category(), "open " + path_);
    }

    ~InputBuffer() override {
        if (owns_fd_) ::close(fd_);
    }

    InputBuffer(const InputBuffer&) = delete;
    InputBuffer& operator=(const InputBuffer&) = delete;

protected:
    int_type underflow() override {
        ssize_t size;
        do {
            size = ::read(fd_, buffer_.data(), buffer_.size());
        } while (size < 0 && errno == EINTR);
        if (size < 0) throw std::system_error(errno, std::generic_category(), "read " + path_);
        if (size == 0) return traits_type::eof();
        setg(buffer_.data(), buffer_.data(), buffer_.data() + size);
        return traits_type::to_int_type(*gptr());
    }

private:
    std::string path_;
    bool owns_fd_;
    int fd_;
    std::array<char, 32 * 1024> buffer_;
};

}  // namespace olv
