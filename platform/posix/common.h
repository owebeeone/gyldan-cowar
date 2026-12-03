#pragma once
#include "gyldan/cowar/native.h"
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <system_error>
#include <utility>

namespace gyldan::cowar {
inline void sysfail(const char *operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}

struct NativeState {
    int fd = -1;
    std::shared_ptr<NativeState> parent;
    std::string name;

    ~NativeState() {
        if (fd >= 0) {
            ::close(fd);
        }
    }
};

struct PosixPlatform {
    static void check_private_parent(const Node &, bool staging);
    static int open_link(const Node &, const std::string &);
    static int open_regular(const Node &, const std::string &, const struct stat &);
    static void extras(const Node &, const struct stat &, Inventory &);
    static void timestamps(const struct stat &, Fields &);
};

inline Bytes text_field(std::string_view s) {
    return {s.begin(), s.end()};
}

inline std::string identity(const struct stat &st) {
    return std::to_string(st.st_dev) + "/" + std::to_string(st.st_ino);
}

inline struct stat status(const Node &node) {
    struct stat st{};
    auto &s = *node.state;
    if (s.fd >= 0) {
        if (fstat(s.fd, &st) < 0) {
            sysfail("fstat");
        }
    } else if (fstatat(s.parent->fd, s.name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) {
        sysfail("fstatat");
    }
    require(identity(st) == node.identity, "source name changed identity");
    return st;
}

inline Kind file_kind(mode_t mode) {
    if (S_ISDIR(mode)) {
        return Kind::directory;
    }
    if (S_ISREG(mode)) {
        return Kind::regular;
    }
    if (S_ISLNK(mode)) {
        return Kind::symlink;
    }
    return Kind::unsupported;
}

inline Node open_node(std::shared_ptr<NativeState> parent, std::string name, int fd,
                      const struct stat &observed) {
    auto state = std::make_shared<NativeState>();
    state->fd = fd;
    state->parent = std::move(parent);
    state->name = std::move(name);
    Node node{state, file_kind(observed.st_mode), identity(observed)};
    status(node);
    return node;
}

inline Bytes encode_time(timespec ts) {
    auto bytes = numeric_field<base::WireI64>(ts.tv_sec);
    base::write<base::WireU32>(bytes, ByteOffset::at(8), static_cast<std::uint32_t>(ts.tv_nsec));
    return bytes;
}

inline timespec decode_time(ByteView bytes) {
    require(bytes.size() == 12, "invalid POSIX timestamp");
    auto seconds = base::read<base::WireI64>(bytes, ByteOffset::zero());
    auto ns = base::read<base::WireU32>(bytes, ByteOffset::at(8));
    require(ns < 1000000000 && std::in_range<time_t>(seconds), "unrepresentable POSIX timestamp");
    return {static_cast<time_t>(seconds), static_cast<long>(ns)};
}

inline off_t file_offset(ByteOffset off) {
    require(NumberAccess::raw(off) <= static_cast<std::uint64_t>(INT64_MAX),
            "native file offset too large");
    return static_cast<off_t>(NumberAccess::raw(off));
}
} // namespace gyldan::cowar
