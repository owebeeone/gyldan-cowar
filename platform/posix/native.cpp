#include "common.h"

namespace gyldan::cowar {
Node Native::child(const Node &dir, const std::string &name) {
    require(component(name), "invalid child component");
    struct stat st{};
    if (fstatat(dir.state->fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) {
        sysfail("inspect child");
    }
    int fd = -1;
    if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) {
        fd = S_ISDIR(st.st_mode) ? openat(dir.state->fd, name.c_str(),
                                          O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_DIRECTORY)
                                 : PosixPlatform::open_regular(dir, name, st);
        if (fd < 0) {
            sysfail("open child");
        }
    }
    if (S_ISLNK(st.st_mode)) {
        fd = PosixPlatform::open_link(dir, name);
    }
    return open_node(dir.state, name, fd, st);
}

Node Native::lock_writer(const Node &dir, const std::string &name) {
    auto pinned = child(dir, name);
    auto st = status(pinned);
    require(pinned.kind == Kind::regular && st.st_nlink == 1, "unsafe Gyldan writer lock");
    int fd = openat(dir.state->fd, name.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        sysfail("open existing Gyldan writer lock");
    }
    auto lease = open_node(dir.state, name, fd, st);
    // OFD locks conflict with Gyldan's F_SETLK writer. Closing another archive
    // input descriptor for the same inode cannot accidentally drop this lease.
    struct flock range{};
    range.l_type = F_WRLCK;
    range.l_whence = SEEK_SET;
    range.l_len = 1;
    int result;
    do {
        result = fcntl(fd, F_OFD_SETLK, &range);
    } while (result < 0 && errno == EINTR);
    if (result < 0) {
        sysfail("acquire Gyldan unit writer lock");
    }
    return lease;
}

Node Native::root(const fs::path &path) {
    auto requested = fs::absolute(path).lexically_normal();
    auto abs = requested == requested.root_path()
                   ? requested
                   : fs::canonical(requested.parent_path()) / requested.filename();
    int fd = open("/", O_DIRECTORY | O_CLOEXEC | O_RDONLY);
    if (fd < 0) {
        sysfail("open root");
    }
    struct stat st{};
    if (fstat(fd, &st) < 0) {
        close(fd);
        sysfail("root identity");
    }
    auto n = open_node({}, "/", fd, st);
    for (const auto &part : abs.relative_path()) {
        if (part == "." || part.empty()) {
            continue;
        }
        if (part == "..") {
            require(n.state->parent != nullptr, "parent above root");
            struct stat p{};
            if (fstat(n.state->parent->fd, &p) < 0) {
                sysfail("parent identity");
            }
            n = {n.state->parent, Kind::directory, identity(p)};
        } else {
            n = child(n, part.native());
        }
        require(n.kind == Kind::directory, "parent is not an ordinary directory");
    }
    return n;
}

std::optional<std::string> Native::reparse_tag(const Node &) {
    return {};
}

std::pair<ByteOffset, ByteOffset> Native::data_range(const Node &n, ByteOffset at, ByteOffset eof) {
    auto start = lseek(n.state->fd, file_offset(at), SEEK_DATA);
    if (start < 0) {
        if (errno == ENXIO) {
            return {eof, eof};
        }
        if (errno == EINVAL || errno == ENOTSUP) {
            return {at, eof};
        }
        sysfail("discover allocated data");
    }
    auto hole = lseek(n.state->fd, start, SEEK_HOLE);
    if (hole < 0) {
        if (errno == ENXIO) {
            return {ByteOffset::at(start), eof};
        }
        if (errno == EINVAL || errno == ENOTSUP) {
            return {at, eof};
        }
        sysfail("discover logical hole");
    }
    return {ByteOffset::at(start), std::min(eof, ByteOffset::at(hole))};
}

std::vector<std::string> Native::names(const Node &dir) {
    int fd = openat(dir.state->fd, ".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        sysfail("enumerate directory");
    }
    DIR *raw = fdopendir(fd);
    if (!raw) {
        close(fd);
        sysfail("fdopendir");
    }
    std::unique_ptr<DIR, decltype(&closedir)> listing(raw, closedir);
    std::vector<std::string> out;
    while (true) {
        errno = 0;
        auto *e = readdir(raw);
        if (!e) {
            if (errno) {
                sysfail("readdir");
            }
            break;
        }
        std::string n = e->d_name;
        if (n != "." && n != "..") {
            require(out.size() < max_records, "too many children");
            out.push_back(std::move(n));
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

Inventory Native::inventory(const Node &node) {
    auto st = status(node);
    Inventory info;
    auto num = [&](auto key, auto value) {
        info.fields[key] = numeric_field<base::WireU32>(static_cast<std::uint32_t>(value));
    };
    num("posix.mode", st.st_mode & 07777);
    num("posix.uid", st.st_uid);
    num("posix.gid", st.st_gid);
    struct utsname domain{};
    if (uname(&domain) == 0) {
        info.fields["posix.domain"] = text_field(domain.nodename);
    } else {
        info.losses.push_back("owner domain unavailable");
    }
    PosixPlatform::timestamps(st, info.fields);
    PosixPlatform::extras(node, st, info);
    if (node.kind == Kind::symlink) {
        std::array<char, max_path + 1> buffer{};
        auto &s = *node.state;
        auto len = readlinkat(s.parent->fd, s.name.c_str(), buffer.data(), buffer.size());
        if (len < 0) {
            sysfail("readlink");
        }
        require(static_cast<std::size_t>(len) < buffer.size(), "link target too long");
        info.target.assign(buffer.data(), len);
        status(node);
    }
    return info;
}

namespace {
Node create_directory(const Node &dir, const std::string &name, bool staging) {
    PosixPlatform::check_private_parent(dir, staging);
    if (mkdirat(dir.state->fd, name.c_str(), 0700) < 0) {
        sysfail("create directory");
    }
    return Native::child(dir, name);
}
} // namespace

Node Native::create_staging(const Node &dir, const std::string &name) {
    require(component(name), "invalid output component");
    // Both mkdirat and unlinkat operate on a name. The parent must protect
    // owner entries from replacement for the lifetime of the operation.
    auto parent = status(dir);
    auto owner = geteuid();
    require((parent.st_uid == owner || parent.st_uid == 0) &&
                ((parent.st_mode & (S_IWGRP | S_IWOTH)) == 0 || (parent.st_mode & S_ISVTX) != 0),
            "destination parent cannot protect private staging entries");
    auto stage = create_directory(dir, name, true);
    auto created = status(stage);
    require(stage.kind == Kind::directory && created.st_uid == owner &&
                (created.st_mode & (S_IRWXG | S_IRWXO)) == 0,
            "destination cannot enforce private staging permissions");
    return stage;
}

Node Native::create(const Node &dir, const std::string &name, Kind kind) {
    require(component(name), "invalid output component");
    if (kind == Kind::directory) {
        return create_directory(dir, name, false);
    }
    int fd = openat(dir.state->fd, name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                    0600);
    if (fd < 0) {
        sysfail("create private file");
    }
    struct stat st{};
    if (fstat(fd, &st) < 0) {
        close(fd);
        sysfail("created file identity");
    }
    return open_node(dir.state, name, fd, st);
}

void Native::remove(const Node &dir, const std::string &name, Kind kind) {
    if (unlinkat(dir.state->fd, name.c_str(), kind == Kind::directory ? AT_REMOVEDIR : 0) < 0) {
        sysfail("remove private staging entry");
    }
}

void Native::remove_staging(const Node &stage) {
    const auto &entry = *stage.state;
    struct stat observed{};
    if (fstatat(entry.parent->fd, entry.name.c_str(), &observed, AT_SYMLINK_NOFOLLOW) < 0) {
        sysfail("inspect private staging entry");
    }
    require(S_ISDIR(observed.st_mode) && identity(observed) == stage.identity,
            "private staging entry changed identity");
    if (unlinkat(entry.parent->fd, entry.name.c_str(), AT_REMOVEDIR) < 0) {
        sysfail("remove private staging directory");
    }
}

void Native::symlink(const Node &dir, const std::string &name, const std::string &target, bool) {
    if (symlinkat(target.c_str(), dir.state->fd, name.c_str()) < 0) {
        sysfail("create symbolic link");
    }
}

void Native::hardlink(const Node &dir, const std::string &name, const Node &src) {
    auto &s = *src.state;
    if (linkat(s.parent->fd, s.name.c_str(), dir.state->fd, name.c_str(), 0) < 0) {
        sysfail("create hard link");
    }
    require(child(dir, name).identity == src.identity, "hard link identity mismatch");
}

void Native::sync(const Node &n) {
    if (n.state->fd >= 0 && fsync(n.state->fd) < 0) {
        sysfail("fsync");
    }
}

bool Native::multiple_links(const Node &n) {
    return status(n).st_nlink > 1;
}

ByteCount Native::length(const Node &f) {
    return ByteCount::bytes(static_cast<std::uint64_t>(status(f).st_size));
}

Bytes Native::read(const Node &f, ByteOffset at, ByteCount size) {
    Bytes bytes(static_cast<std::size_t>(NumberAccess::raw(size)));
    std::size_t done = 0;
    while (done < bytes.size()) {
        auto n = pread(f.state->fd, bytes.data() + done, bytes.size() - done,
                       file_offset(at + ByteCount::bytes(done)));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            sysfail("pread");
        }
        require(n != 0, "unexpected EOF");
        done += static_cast<std::size_t>(n);
    }
    return bytes;
}

void Native::write(const Node &f, ByteOffset at, ByteView bytes) {
    while (!bytes.empty()) {
        auto n = pwrite(f.state->fd, bytes.data(), bytes.size(), file_offset(at));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            sysfail("pwrite");
        }
        require(n != 0, "short write");
        at = at + ByteCount::bytes(n);
        bytes = bytes.subspan(n);
    }
}

void Native::resize(const Node &f, ByteCount size) {
    if (ftruncate(f.state->fd, file_offset(ByteOffset::at(NumberAccess::raw(size)))) < 0) {
        sysfail("set length");
    }
}

std::string Native::name(const fs::path &p) {
    return p.native();
}

fs::path Native::decode(const std::string &n, Platform) {
    return fs::path(n);
}

void Native::validate_name(const std::string &n, Platform, bool) {
    require(component(n), "unrepresentable name");
}

std::string Native::link_target(const std::string &t, Platform source) {
    auto result = t;
    if (source == Platform::windows_fs) {
        require(t.find(':') == t.npos && t.front() != '\\' && t.front() != '/',
                "rooted Windows link target cannot be represented on POSIX");
        std::replace(result.begin(), result.end(), '\\', '/');
    }
    return result;
}

std::vector<std::string> Native::replay(const Node &n, const Fields &fields, Platform source,
                                        Fidelity) {
    std::vector<std::string> losses;
    if (source == Platform::linux_fs || source == Platform::apple_fs) {
        auto time = [&](const char *key) {
            auto it = fields.find(key);
            if (it == fields.end()) {
                return timespec{0, UTIME_OMIT};
            }
            return decode_time(it->second);
        };
        timespec times[]{time("posix.atime"), time("posix.mtime")};
        auto &s = *n.state;
        int res = s.fd >= 0 ? futimens(s.fd, times)
                            : utimensat(s.parent->fd, s.name.c_str(), times, AT_SYMLINK_NOFOLLOW);
        if (res < 0) {
            losses.push_back("timestamp replay unavailable");
        }
    }
    auto now = inventory(n);
    for (auto &[k, v] : fields) {
        auto i = now.fields.find(k);
        if (source != platform() || i == now.fields.end() || i->second != v) {
            losses.push_back(k + " retained in archive");
        }
    }
    return losses;
}
} // namespace gyldan::cowar
