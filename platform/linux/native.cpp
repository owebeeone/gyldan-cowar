#include "../posix/common.h"
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <sys/syscall.h>

namespace gyldan::cowar {
void PosixPlatform::check_private_parent(const Node &, bool) {
    // Requested mode 0700 masks inherited POSIX ACL grants at mkdirat.
}

int PosixPlatform::open_link(const Node &, const std::string &) {
    return -1; // Inspect link metadata with parent-relative, no-follow operations.
}

int PosixPlatform::open_regular(const Node &dir, const std::string &name,
                                const struct stat &observed) {
    NativeState pinned;
    pinned.fd = openat(dir.state->fd, name.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (pinned.fd < 0) {
        sysfail("pin source entry");
    }
    struct stat actual{};
    if (fstat(pinned.fd, &actual) < 0) {
        sysfail("inspect pinned entry");
    }
    require(S_ISREG(actual.st_mode) && identity(actual) == identity(observed),
            "source file changed before open");
    auto path = "/proc/self/fd/" + std::to_string(pinned.fd);
    return open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
}

Platform Native::platform() {
    return Platform::linux_fs;
}

ByteCount Native::alignment(const Node &f) {
    struct statvfs v{};
    if (fstatvfs(f.state->fd, &v) < 0) {
        sysfail("volume geometry");
    }
    return ByteCount::bytes(v.f_frsize ? v.f_frsize : v.f_bsize);
}

Clone Native::clone(const Node &src, ByteOffset from, const Node &dst, ByteOffset to,
                    ByteCount size) {
    file_clone_range range{};
    range.src_fd = src.state->fd;
    range.src_offset = NumberAccess::raw(from);
    range.src_length = NumberAccess::raw(size);
    range.dest_offset = NumberAccess::raw(to);
    if (ioctl(dst.state->fd, FICLONERANGE, &range) == 0) {
        return Clone::shared;
    }
    if (errno == EXDEV || errno == EINVAL || errno == EOPNOTSUPP || errno == ENOTTY ||
        errno == EMLINK) {
        return Clone::copy;
    }
    sysfail("FICLONERANGE");
    return Clone::copy;
}

void Native::publish(const Node &dir, const std::string &temp, const Node &dest,
                     const std::string &name) {
    if (syscall(SYS_renameat2, dir.state->fd, temp.c_str(), dest.state->fd, name.c_str(),
                RENAME_NOREPLACE) < 0) {
        sysfail("publish without replace");
    }
}

Node Native::stream(const Node &file, const std::string &name, bool) {
    require(name.empty(), "named stream unsupported on Linux");
    return file;
}

void PosixPlatform::timestamps(const struct stat &st, Fields &fields) {
    auto add = [&](std::string key, timespec ts) { fields[key] = encode_time(ts); };
    add("posix.atime", st.st_atim);
    add("posix.mtime", st.st_mtim);
    add("posix.ctime", st.st_ctim);
}

void PosixPlatform::extras(const Node &node, const struct stat &, Inventory &info) {
    if (geteuid() != 0) {
        info.losses.push_back("privileged xattr visibility unconfirmed");
    }
    auto &s = *node.state;
    auto path = s.parent ? "/proc/self/fd/" + std::to_string(s.parent->fd) + "/" + s.name : "/";
    struct statx sx{};
    if (statx(s.fd >= 0 ? s.fd : s.parent->fd, s.fd >= 0 ? "" : s.name.c_str(),
              s.fd >= 0 ? AT_EMPTY_PATH : AT_SYMLINK_NOFOLLOW, STATX_BTIME, &sx) == 0 &&
        (sx.stx_mask & STATX_BTIME)) {
        info.fields["linux.birth"] = encode_time(
            {static_cast<time_t>(sx.stx_btime.tv_sec), static_cast<long>(sx.stx_btime.tv_nsec)});
    }
    if (s.fd >= 0) {
        int flags{};
        if (ioctl(s.fd, FS_IOC_GETFLAGS, &flags) == 0) {
            info.fields["linux.flags"] =
                numeric_field<base::WireU32>(static_cast<std::uint32_t>(flags));
        } else if (errno != ENOTTY && errno != EOPNOTSUPP) {
            info.losses.push_back("filesystem flags unavailable");
        }
    }
    auto list = [&](char *buf, std::size_t size) {
        return s.fd >= 0 ? flistxattr(s.fd, buf, size) : llistxattr(path.c_str(), buf, size);
    };
    auto size = list(nullptr, 0);
    if (size < 0) {
        if (errno != ENOTSUP) {
            info.losses.push_back("extended attributes and ACL inventory unavailable");
        }
        return;
    }
    require(static_cast<std::uint64_t>(size) <= NumberAccess::raw(max_field),
            "xattr inventory too large");
    std::vector<char> names(size);
    if (size && list(names.data(), names.size()) != size) {
        throw std::runtime_error("xattr inventory changed");
    }
    for (std::size_t at = 0; at < names.size();) {
        std::string key(names.data() + at);
        at += key.size() + 1;
        auto get = [&](void *buf, std::size_t n) {
            return s.fd >= 0 ? fgetxattr(s.fd, key.c_str(), buf, n)
                             : lgetxattr(path.c_str(), key.c_str(), buf, n);
        };
        auto len = get(nullptr, 0);
        if (len < 0 || static_cast<std::uint64_t>(len) > NumberAccess::raw(max_field)) {
            info.losses.push_back("xattr unavailable: " + key);
            continue;
        }
        Bytes bytes(len);
        if (get(bytes.data(), bytes.size()) != len) {
            info.losses.push_back("xattr changed: " + key);
            continue;
        }
        info.fields["xattr." + key] = std::move(bytes);
    }
    status(node);
}
} // namespace gyldan::cowar
