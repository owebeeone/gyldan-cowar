#include "../posix/common.h"
#include <sys/acl.h>
#include <sys/mount.h>
#include <sys/xattr.h>
#include <stdio.h>

namespace gyldan::cowar {
int PosixPlatform::open_link(const Node &dir, const std::string &name) {
    int fd = openat(dir.state->fd, name.c_str(), O_SYMLINK | O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        sysfail("inspect symbolic link");
    }
    return fd;
}

int PosixPlatform::open_regular(const Node &dir, const std::string &name, const struct stat &) {
    return openat(dir.state->fd, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
}

void PosixPlatform::check_private_parent(const Node &dir) {
    auto acl = acl_get_fd_np(dir.state->fd, ACL_TYPE_EXTENDED);
    if (!acl) {
        if (errno == ENOENT) {
            return;
        }
        sysfail("inspect staging parent ACL");
    }
    std::unique_ptr<void, decltype(&acl_free)> owner(acl, acl_free);
    acl_entry_t entry{};
    int index = ACL_FIRST_ENTRY;
    while (acl_get_entry(acl, index, &entry) == 0) {
        index = ACL_NEXT_ENTRY;
        acl_tag_t tag{};
        acl_flagset_t flags{};
        if (acl_get_tag_type(entry, &tag) < 0 || acl_get_flagset_np(entry, &flags) < 0) {
            sysfail("inspect inherited ACL");
        }
        if (tag == ACL_EXTENDED_ALLOW) {
            auto files = acl_get_flag_np(flags, ACL_ENTRY_FILE_INHERIT);
            auto dirs = acl_get_flag_np(flags, ACL_ENTRY_DIRECTORY_INHERIT);
            require(files == 0 && dirs == 0, "staging parent has an inheritable allow ACL");
        }
    }
}

Platform Native::platform() {
    return Platform::apple_fs;
}

ByteCount Native::alignment(const Node &) {
    return min_page;
}

Clone Native::clone(const Node &, ByteOffset, const Node &, ByteOffset, ByteCount) {
    return Clone::copy;
}

void Native::publish(const Node &dir, const std::string &temp, const Node &dest,
                     const std::string &name) {
    if (renameatx_np(dir.state->fd, temp.c_str(), dest.state->fd, name.c_str(), RENAME_EXCL) < 0) {
        sysfail("publish without replace");
    }
}

Node Native::stream(const Node &file, const std::string &name, bool create) {
    if (name.empty()) {
        return file;
    }
    require(name == "com.apple.ResourceFork" && file.kind == Kind::regular, "unknown native fork");
    char path[PATH_MAX];
    if (fcntl(file.state->fd, F_GETPATH, path) < 0) {
        sysfail("bound file path");
    }
    // Resolve a named fork only in private restore staging; source lookup is identity checked.
    auto owner = Native::root(fs::path(path).parent_path());
    auto pinned = Native::child(owner, fs::path(path).filename().native());
    require(pinned.identity == file.identity, "fork owner changed");
    auto leaf = fs::path(path).filename().native() + "/..namedfork/rsrc";
    int fd = openat(owner.state->fd, leaf.c_str(),
                    (create ? (O_RDWR | O_CREAT) : O_RDONLY) | O_CLOEXEC, 0600);
    if (fd < 0) {
        sysfail("open resource fork");
    }
    struct stat st{};
    if (fstat(fd, &st) < 0) {
        close(fd);
        sysfail("inspect resource fork");
    }
    if (identity(st) != file.identity) {
        close(fd);
        throw std::runtime_error("resource fork identity mismatch");
    }
    return open_node(owner.state, leaf, fd, st);
}

void PosixPlatform::timestamps(const struct stat &st, Fields &fields) {
    auto add = [&](std::string key, timespec ts) { fields[key] = encode_time(ts); };
    add("posix.atime", st.st_atimespec);
    add("posix.mtime", st.st_mtimespec);
    add("posix.ctime", st.st_ctimespec);
    add("apple.birth", st.st_birthtimespec);
    fields["apple.flags"] = numeric_field<base::WireU32>(st.st_flags);
}

void PosixPlatform::extras(const Node &n, const struct stat &, Inventory &info) {
    auto fd = n.state->fd;
    if (fd < 0) {
        info.losses.push_back("link native ACL and xattrs unavailable");
        return;
    }
    auto acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
    if (acl) {
        ssize_t len{};
        auto text = acl_to_text(acl, &len);
        if (text) {
            info.fields["apple.acl"] = Bytes(text, text + len);
            acl_free(text);
        } else {
            info.losses.push_back("ACL unreadable");
        }
        acl_free(acl);
    } else if (errno != ENOENT) {
        info.losses.push_back("ACL unavailable");
    }
    auto size = flistxattr(fd, nullptr, 0, 0);
    if (size < 0) {
        if (errno == ENOTSUP) {
            return;
        }
        info.unknown_streams = true;
        info.losses.push_back("xattr inventory unavailable");
        return;
    }
    require(static_cast<std::uint64_t>(size) <= NumberAccess::raw(max_field),
            "xattr inventory too large");
    std::vector<char> names(size);
    if (size && flistxattr(fd, names.data(), size, 0) != size) {
        throw std::runtime_error("xattr inventory changed");
    }
    for (std::size_t at = 0; at < names.size();) {
        std::string key(names.data() + at);
        at += key.size() + 1;
        if (key == "com.apple.ResourceFork") {
            info.streams.push_back(key);
            continue;
        }
        auto len = fgetxattr(fd, key.c_str(), nullptr, 0, 0, 0);
        if (len < 0 || static_cast<std::uint64_t>(len) > NumberAccess::raw(max_field)) {
            info.losses.push_back("xattr unavailable: " + key);
            continue;
        }
        Bytes value(len);
        if (fgetxattr(fd, key.c_str(), value.data(), value.size(), 0, 0) != len) {
            info.losses.push_back("xattr changed: " + key);
            continue;
        }
        info.fields["xattr." + key] = std::move(value);
    }
}
} // namespace gyldan::cowar
