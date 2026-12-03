#include "../posix/common.h"
#include <sys/acl.h>
#include <sys/clonefile.h>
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

void PosixPlatform::check_private_parent(const Node &dir, bool staging) {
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
            if (staging) {
                acl_permset_t permissions{};
                if (acl_get_permset(entry, &permissions) < 0) {
                    sysfail("inspect staging parent permissions");
                }
                // An allow ACE for deleting children can override the sticky bit.
                require(acl_get_perm_np(permissions, ACL_DELETE_CHILD) == 0 &&
                            acl_get_perm_np(permissions, ACL_WRITE_SECURITY) == 0 &&
                            acl_get_perm_np(permissions, ACL_CHANGE_OWNER) == 0,
                        "destination ACL cannot protect private staging entries");
            }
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

namespace {
bool clone_ineligible(int error) {
    return error == ENOTSUP || error == EXDEV || error == EINVAL || error == EPERM ||
           error == EACCES || error == ENOTTY;
}

std::optional<std::vector<std::string>> attribute_names(int fd) {
    const auto size = flistxattr(fd, nullptr, 0, 0);
    if (size < 0) {
        if (clone_ineligible(errno)) {
            return {};
        }
        sysfail("inspect clone attributes");
    }
    if (static_cast<std::uint64_t>(size) > NumberAccess::raw(max_field)) {
        return {};
    }
    std::string names(static_cast<std::size_t>(size), '\0');
    if (size && flistxattr(fd, names.data(), names.size(), 0) != size) {
        sysfail("read clone attribute names");
    }
    std::vector<std::string> result;
    for (std::size_t at = 0; at < names.size();) {
        const auto end = names.find('\0', at);
        require(end != names.npos && end != at, "invalid clone attribute inventory");
        result.push_back(names.substr(at, end - at));
        at = end + 1;
    }
    return result;
}

bool fresh_provenance(const Node &dir, int clone) {
    constexpr auto provenance = "com.apple.provenance";
    auto name = ".cowar-provenance-" + std::to_string(arc4random());
    auto fresh = Native::create(dir, name, Kind::regular);
    Native::remove(dir, name, Kind::regular);
    auto read = [&](int fd) -> std::optional<Bytes> {
        const auto size = fgetxattr(fd, provenance, nullptr, 0, 0, 0);
        if (size < 0) {
            if (errno == ENOATTR || clone_ineligible(errno)) {
                return {};
            }
            sysfail("inspect clone provenance");
        }
        if (static_cast<std::uint64_t>(size) > NumberAccess::raw(max_field)) {
            return {};
        }
        Bytes value(size);
        if (fgetxattr(fd, provenance, value.data(), value.size(), 0, 0) != size) {
            sysfail("read clone provenance");
        }
        return value;
    };
    const auto expected = read(fresh.state->fd);
    return expected && read(clone) == expected;
}

bool neutral_attributes(const Node &dir, int fd) {
    auto names = attribute_names(fd);
    if (!names) {
        return false;
    }
    std::vector<std::string> retained;
    for (const auto &name : *names) {
        // Removing decmpfs can change the data fork and its allocation.
        if (name == "com.apple.decmpfs") {
            return false;
        }
        if (name == "com.apple.provenance") {
            // Keep the OS-applied label only if a newly created stage has
            // the same label. An unrelated inherited label is ineligible.
            if (!fresh_provenance(dir, fd)) {
                return false;
            }
            retained.push_back(name);
        } else if (fremovexattr(fd, name.c_str(), 0) < 0) {
            if (clone_ineligible(errno)) {
                return false;
            }
            sysfail("remove inherited clone attribute");
        }
    }
    return attribute_names(fd) == std::optional(retained);
}
} // namespace

std::optional<ByteCount> Native::whole_clone_granularity(const Node &dir) {
    struct statfs volume{};
    if (fstatfs(dir.state->fd, &volume) < 0) {
        sysfail("identify clone target volume");
    }
    if (std::string_view(volume.f_fstypename) != "apfs") {
        return {};
    }
    constexpr auto estimated_write_granule = ByteCount::bytes(16 * 1024);
    return std::max(estimated_write_granule, ByteCount::bytes(volume.f_bsize));
}

std::optional<Node> Native::whole_clone(const Node &src, const Node &dir, const std::string &name) {
    require(component(name) && dir.kind == Kind::directory, "invalid whole-file clone target");
    auto source = status(src);
    auto target = status(dir);
    if (src.kind != Kind::regular || source.st_dev != target.st_dev || source.st_flags != 0 ||
        target.st_uid != geteuid() || (target.st_mode & (S_IRWXG | S_IRWXO)) ||
        !whole_clone_granularity(dir)) {
        return {};
    }
    // A nonempty effective ACL is outside the qualified private directory case.
    std::unique_ptr<void, decltype(&acl_free)> acl(acl_get_fd_np(dir.state->fd, ACL_TYPE_EXTENDED),
                                                   acl_free);
    if (acl) {
        acl_entry_t entry{};
        if (acl_get_entry(static_cast<acl_t>(acl.get()), ACL_FIRST_ENTRY, &entry) == 0) {
            return {};
        }
    } else if (errno != ENOENT) {
        if (clone_ineligible(errno)) {
            return {};
        }
        sysfail("inspect private clone directory ACL");
    }
    constexpr auto flags = CLONE_NOOWNERCOPY | CLONE_NOFOLLOW;
    if (fclonefileat(src.state->fd, dir.state->fd, name.c_str(), flags) < 0) {
        if (clone_ineligible(errno)) {
            return {};
        }
        sysfail("clone whole file");
    }
    auto prepare = [&]() -> std::optional<Node> {
        struct stat st{};
        if (fstatat(dir.state->fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) {
            sysfail("identify private clone");
        }
        require(S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_nlink == 1 &&
                    identity(st) != src.identity,
                "unsafe private clone identity");
        // The receiving owner can clear user-settable flags. Privileged writers
        // that can set system flags are within the private staging trust boundary.
        if (st.st_flags) {
            auto metadata = openat(dir.state->fd, name.c_str(), O_EVTONLY | O_NOFOLLOW | O_CLOEXEC);
            if (metadata < 0) {
                sysfail("open private clone metadata");
            }
            auto held = open_node(dir.state, name, metadata, st);
            const auto compression = st.st_flags & UF_COMPRESSED;
            if (fchflags(held.state->fd, compression) < 0) {
                sysfail("clear private clone flags");
            }
            if (compression) {
                return {};
            }
        }
        constexpr mode_t private_mode = S_IRUSR | S_IWUSR;
        if (fchmodat(dir.state->fd, name.c_str(), private_mode, AT_SYMLINK_NOFOLLOW) < 0) {
            if (clone_ineligible(errno)) {
                return {};
            }
            sysfail("normalize private clone access");
        }
        int fd = openat(dir.state->fd, name.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) {
            if (clone_ineligible(errno)) {
                return {};
            }
            sysfail("open prepared private clone");
        }
        auto file = open_node(dir.state, name, fd, st);
        const auto access = status(file);
        require((access.st_mode & ALLPERMS) == private_mode && access.st_flags == 0,
                "prepared clone access differs from private staging");
        if (!neutral_attributes(dir, fd)) {
            return {};
        }
        return file;
    };
    std::optional<Node> result;
    try {
        result = prepare();
    } catch (const std::exception &failure) {
        // A partially prepared clone may no longer be openable as a normal
        // input. Remove its private entry directly before unwinding.
        try {
            remove(dir, name, Kind::regular);
        } catch (const std::exception &cleanup) {
            throw std::runtime_error(std::string(failure.what()) +
                                     ". Private clone cleanup failed. " + cleanup.what());
        }
        throw;
    }
    if (!result) {
        remove(dir, name, Kind::regular);
    }
    return result;
}

AllocationCoverage Native::allocation_coverage(const Node &file, ByteOffset from, ByteOffset to) {
    // F_LOG2PHYS_EXT reports the physically allocated run, including sub-page gaps.
    // SEEK_HOLE alone can treat the whole file as data when holes cannot be reported.
    constexpr std::size_t max_extents = 4096;
    for (std::size_t extents = 0; from < to && extents < max_extents; ++extents) {
        const auto remaining = distance(from, to);
        struct log2phys location{};
        location.l2p_devoffset = file_offset(from);
        location.l2p_contigbytes = file_offset(ByteOffset::zero() + remaining);
        if (fcntl(file.state->fd, F_LOG2PHYS_EXT, &location) < 0) {
            if (clone_ineligible(errno) || errno == ERANGE || errno == ENXIO) {
                return AllocationCoverage::incomplete;
            }
            sysfail("map allocated clone bytes");
        }
        if (location.l2p_devoffset < 0 || location.l2p_contigbytes <= 0) {
            return AllocationCoverage::incomplete;
        }
        from = from + std::min(remaining, ByteCount::bytes(location.l2p_contigbytes));
    }
    return from == to ? AllocationCoverage::complete : AllocationCoverage::incomplete;
}

bool Native::punch_hole(const Node &file, ByteOffset from, ByteCount size) {
    fpunchhole_t hole{};
    hole.fp_offset = file_offset(from);
    hole.fp_length = file_offset(ByteOffset::zero() + size);
    if (fcntl(file.state->fd, F_PUNCHHOLE, &hole) == 0) {
        const auto data = lseek(file.state->fd, hole.fp_offset, SEEK_DATA);
        if (data < 0 && errno != ENXIO) {
            if (clone_ineligible(errno)) {
                return false;
            }
            sysfail("check cleared APFS range");
        }
        return data < 0 || data >= file_offset(from + size);
    }
    if (clone_ineligible(errno)) {
        return false;
    }
    sysfail("clear inherited data for sparse restore");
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
