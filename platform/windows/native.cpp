#include "gyldan/cowar/native.h"
#include <windows.h>
#include <winioctl.h>
#include <aclapi.h>
#include <winternl.h>
#include <cstring>
#include <sddl.h>
#include <system_error>
#include <cwctype>

namespace gyldan::cowar {
namespace {
[[noreturn]] void winfail(const char *op, DWORD code = GetLastError()) {
    throw std::system_error(static_cast<int>(code), std::system_category(), op);
}

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;

    ~Handle() {
        if (value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

struct Local {
    void *value = nullptr;

    ~Local() {
        if (value) {
            LocalFree(value);
        }
    }
};

std::string utf8(std::wstring_view s) {
    // WTF-8 preserves lone UTF-16 surrogates as well as valid surrogate pairs.
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        unsigned c = s[i];
        if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.size() && s[i + 1] >= 0xdc00 &&
            s[i + 1] <= 0xdfff) {
            c = 0x10000 + ((c - 0xd800) << 10) + (s[++i] - 0xdc00);
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else {
            auto emit = [&](unsigned x) { out += static_cast<char>(x); };
            if (c < 0x800) {
                emit(0xc0 | (c >> 6));
            } else if (c < 0x10000) {
                emit(0xe0 | (c >> 12));
                emit(0x80 | ((c >> 6) & 63));
            } else {
                emit(0xf0 | (c >> 18));
                emit(0x80 | ((c >> 12) & 63));
                emit(0x80 | ((c >> 6) & 63));
            }
            emit(0x80 | (c & 63));
        }
    }
    return out;
}

std::wstring wide(std::string_view s, bool wtf) {
    std::wstring out;
    for (std::size_t i = 0; i < s.size();) {
        unsigned c = static_cast<unsigned char>(s[i++]);
        unsigned more = 0, minimum = 0;
        if (c >= 128) {
            if ((c & 0xe0) == 0xc0) {
                more = 1;
                minimum = 128;
                c &= 31;
            } else if ((c & 0xf0) == 0xe0) {
                more = 2;
                minimum = 2048;
                c &= 15;
            } else if ((c & 0xf8) == 0xf0) {
                more = 3;
                minimum = 65536;
                c &= 7;
            } else {
                throw std::runtime_error("name encoding not representable");
            }
        }
        for (unsigned j = 0; j < more; ++j) {
            require(i < s.size(), "truncated name");
            auto b = static_cast<unsigned char>(s[i++]);
            require((b & 0xc0) == 0x80, "invalid name encoding");
            c = (c << 6) | (b & 63);
        }
        require(c >= minimum && c <= 0x10ffff && (wtf || c < 0xd800 || c > 0xdfff),
                "unrepresentable name encoding");
        if (c <= 0xffff) {
            out += static_cast<wchar_t>(c);
        } else {
            c -= 65536;
            out += static_cast<wchar_t>(0xd800 + (c >> 10));
            out += static_cast<wchar_t>(0xdc00 + (c & 1023));
        }
    }
    require(utf8(out) == s, "noncanonical name encoding");
    return out;
}

struct PrivateAccess {
    Local descriptor;

    PrivateAccess() {
        HANDLE raw{};
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) {
            winfail("open process token");
        }
        Handle token{raw};
        DWORD size{};
        GetTokenInformation(raw, TokenUser, nullptr, 0, &size);
        Bytes storage(size);
        if (!GetTokenInformation(raw, TokenUser, storage.data(), size, &size)) {
            winfail("read token owner");
        }
        LPWSTR sid = nullptr;
        if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(storage.data())->User.Sid,
                                    &sid)) {
            winfail("format SID");
        }
        Local sid_owner{sid};
        auto sddl = std::wstring(L"D:P(A;OICI;FA;;;") + sid + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                  &descriptor.value, nullptr)) {
            winfail("build private security descriptor");
        }
    }
};

Bytes narrow_bytes(std::string s) {
    return {s.begin(), s.end()};
}
} // namespace

struct NativeState {
    Handle handle;
    fs::path path;
    std::shared_ptr<NativeState> parent;
};

namespace {
Node opened(const fs::path &path, std::shared_ptr<NativeState> parent, DWORD access = GENERIC_READ,
            bool create = false, ULONG options = FILE_OPEN_REPARSE_POINT) {
    auto s = std::make_shared<NativeState>();
    s->path = path;
    s->parent = std::move(parent);
    std::optional<PrivateAccess> protection;
    if (create) {
        protection.emplace();
    }
    if (s->parent) {
        auto leaf = path.filename().native();
        require(leaf.size() <= 32767, "native name too long");
        UNICODE_STRING name{};
        name.Buffer = leaf.data();
        name.Length = static_cast<USHORT>(leaf.size() * sizeof(wchar_t));
        name.MaximumLength = name.Length;
        OBJECT_ATTRIBUTES object{};
        object.Length = sizeof(object);
        object.RootDirectory = s->parent->handle.value;
        object.ObjectName = &name;
        object.SecurityDescriptor = protection ? protection->descriptor.value : nullptr;
        IO_STATUS_BLOCK result{};
        HANDLE file = INVALID_HANDLE_VALUE;
        const auto status = NtCreateFile(
            &file, access | SYNCHRONIZE, &object, &result, nullptr, FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ | FILE_SHARE_WRITE, create ? FILE_CREATE : FILE_OPEN,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_FOR_BACKUP_INTENT | options, nullptr, 0);
        if (status < 0) {
            winfail("open relative filesystem object", RtlNtStatusToDosError(status));
        }
        s->handle.value = file;
    } else {
        s->handle.value = CreateFileW(
            path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (s->handle.value == INVALID_HANDLE_VALUE) {
            winfail("open volume root");
        }
    }
    FILE_ATTRIBUTE_TAG_INFO tag{};
    FILE_ID_INFO id{};
    auto h = s->handle.value;
    if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag)) ||
        !GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof(id))) {
        winfail("inspect object");
    }
    auto kind = (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? Kind::directory : Kind::regular;
    if (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        kind = tag.ReparseTag == IO_REPARSE_TAG_SYMLINK ? Kind::symlink : Kind::unsupported;
    }
    std::string key(reinterpret_cast<const char *>(&id.VolumeSerialNumber),
                    sizeof(id.VolumeSerialNumber));
    key.append(reinterpret_cast<const char *>(id.FileId.Identifier), sizeof(id.FileId.Identifier));
    return {s, kind, key};
}

Node create_directory(const Node &dir, const fs::path &leaf, DWORD access) {
    DWORD flags{};
    if (!GetVolumeInformationByHandleW(dir.state->handle.value, nullptr, 0, nullptr, nullptr,
                                       &flags, nullptr, 0)) {
        winfail("inspect staging volume permissions");
    }
    require((flags & FILE_PERSISTENT_ACLS) != 0, "destination cannot enforce private staging ACLs");
    return opened(dir.state->path / leaf, dir.state, access, true, FILE_DIRECTORY_FILE);
}

std::uint64_t filetime(LARGE_INTEGER t) {
    return static_cast<std::uint64_t>(t.QuadPart);
}

void extended_attributes(HANDLE handle, Inventory &inventory) {
    using Query = NTSTATUS(NTAPI *)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, BOOLEAN, PVOID, ULONG,
                                    PULONG, BOOLEAN);
    static auto query =
        reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryEaFile"));
    if (!query) {
        inventory.losses.push_back("extended attribute inventory unavailable");
        return;
    }
    // One EA in each response; its native length fields select the exact opaque bytes.
    Bytes buffer(128 * 1024);
    BOOLEAN restart = TRUE;
    for (;;) {
        IO_STATUS_BLOCK result{};
        auto status = static_cast<ULONG>(query(handle, &result, buffer.data(),
                                               static_cast<ULONG>(buffer.size()), TRUE, nullptr, 0,
                                               nullptr, restart));
        restart = FALSE;
        constexpr ULONG no_eas = 0xc0000052u, end_of_eas = 0x80000012u, unsupported = 0xc000004fu,
                        invalid_device_request = 0xc0000010u;
        if (status == no_eas || status == end_of_eas || status == unsupported ||
            status == invalid_device_request) {
            return;
        }
        if (status != 0) {
            inventory.losses.push_back("extended attribute inventory unavailable (" +
                                       std::to_string(status) + ")");
            return;
        }
        auto size = result.Information;
        require(size >= 9 && size <= buffer.size(), "invalid native EA length");
        std::uint16_t payload{};
        std::memcpy(&payload, buffer.data() + 6, sizeof(payload));
        auto namesize = buffer[5];
        auto data_at = 9u + namesize;
        require(data_at + payload <= size && buffer[data_at - 1] == 0, "invalid native EA");
        std::string key(reinterpret_cast<const char *>(buffer.data() + 8), namesize);
        Bytes value{buffer[4]};
        value.insert(value.end(), buffer.begin() + data_at, buffer.begin() + data_at + payload);
        require(inventory.fields.emplace("win.ea." + key, std::move(value)).second,
                "EA inventory changed");
    }
}

void security(HANDLE h, SECURITY_INFORMATION flags, std::string key, Inventory &inv) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    auto error = GetSecurityInfo(h, SE_FILE_OBJECT, flags, nullptr, nullptr, nullptr, nullptr, &sd);
    Local owner{sd};
    if (error != ERROR_SUCCESS) {
        inv.losses.push_back(key + " unavailable (" + std::to_string(error) + ")");
        return;
    }
    LPWSTR text = nullptr;
    if (!ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1, flags, &text,
                                                              nullptr)) {
        winfail("encode security descriptor");
    }
    Local owned{text};
    inv.fields[key] = narrow_bytes(utf8(text));
}
} // namespace

Platform Native::platform() {
    return Platform::windows_fs;
}

std::string Native::name(const fs::path &p) {
    return utf8(p.native());
}

fs::path Native::decode(const std::string &n, Platform source) {
    return fs::path(wide(n, source == platform()));
}

void Native::validate_name(const std::string &n, Platform source, bool) {
    require(component(n), "invalid Windows component");
    auto s = decode(n, source).native();
    require(s.size() <= 255 && s.back() != L'.' && s.back() != L' ' &&
                s.find_first_of(L"\\/:*?\"<>|") == s.npos &&
                std::none_of(s.begin(), s.end(), [](auto c) { return c < 32; }),
            "unrepresentable Windows component");
    auto stem = s.substr(0, s.find(L'.'));
    while (!stem.empty() && stem.back() == L' ') {
        stem.pop_back();
    }
    std::transform(stem.begin(), stem.end(), stem.begin(),
                   [](auto c) { return static_cast<wchar_t>(std::towupper(c)); });
    require(
        stem != L"CON" && stem != L"NUL" && stem != L"AUX" && stem != L"PRN" && stem != L"CONIN$" &&
            stem != L"CONOUT$" &&
            !(stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")) &&
              std::wstring_view(L"0123456789\u00b9\u00b2\u00b3").find(stem.back()) != stem.npos),
        "reserved Windows name");
}

std::string Native::link_target(const std::string &t, Platform src) {
    require(src == platform() || t.find('\\') == t.npos,
            "POSIX backslash target cannot be represented on Windows");
    return name(decode(t, src));
}

Node Native::root(const fs::path &p) {
    auto path = fs::absolute(p).lexically_normal();
    auto n = opened(path.root_path(), {});
    for (auto &v : path.relative_path()) {
        if (v.empty() || v == L".") {
            continue;
        }
        n = child(n, name(v));
        require(n.kind == Kind::directory, "non-directory or reparse ancestor");
    }
    return n;
}

Node Native::child(const Node &p, const std::string &n) {
    validate_name(n, platform(), false);
    return opened(p.state->path / decode(n, platform()), p.state);
}

Node Native::lock_writer(const Node &dir, const std::string &name) {
    auto lease =
        opened(dir.state->path / decode(name, platform()), dir.state, GENERIC_READ | GENERIC_WRITE);
    require(lease.kind == Kind::regular && !multiple_links(lease), "unsafe Gyldan writer lock");
    OVERLAPPED range{};
    if (!LockFileEx(lease.state->handle.value, LOCKFILE_FAIL_IMMEDIATELY | LOCKFILE_EXCLUSIVE_LOCK,
                    0, 1, 0, &range)) {
        winfail("acquire Gyldan unit writer lock");
    }
    return lease;
}

std::vector<std::string> Native::names(const Node &p) {
    std::vector<std::string> names;
    alignas(FILE_ID_BOTH_DIR_INFO) std::array<std::byte, 64 * 1024> buffer{};
    auto query = FileIdBothDirectoryRestartInfo;
    while (GetFileInformationByHandleEx(p.state->handle.value, query, buffer.data(),
                                        static_cast<DWORD>(buffer.size()))) {
        query = FileIdBothDirectoryInfo;
        std::size_t at = 0;
        for (;;) {
            auto *row = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO *>(buffer.data() + at);
            require(row->FileNameLength % 2 == 0 &&
                        row->FileNameLength <=
                            buffer.size() - at - FIELD_OFFSET(FILE_ID_BOTH_DIR_INFO, FileName),
                    "invalid directory name length");
            std::wstring_view text(row->FileName, row->FileNameLength / 2);
            if (text != L"." && text != L"..") {
                require(names.size() < max_records, "too many children");
                names.push_back(utf8(text));
            }
            if (!row->NextEntryOffset) {
                break;
            }
            require(row->NextEntryOffset % 8 == 0 &&
                        row->NextEntryOffset <= buffer.size() - at - sizeof(FILE_ID_BOTH_DIR_INFO),
                    "invalid directory reply");
            at += row->NextEntryOffset;
        }
    }
    if (GetLastError() != ERROR_NO_MORE_FILES && GetLastError() != ERROR_FILE_NOT_FOUND) {
        winfail("enumerate bound directory");
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::optional<std::string> Native::reparse_tag(const Node &n) {
    FILE_ATTRIBUTE_TAG_INFO tag{};
    if (!GetFileInformationByHandleEx(n.state->handle.value, FileAttributeTagInfo, &tag,
                                      sizeof(tag))) {
        winfail("read reparse tag");
    }
    if (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        return "Windows reparse tag " + std::to_string(tag.ReparseTag);
    }
    return {};
}

std::pair<ByteOffset, ByteOffset> Native::data_range(const Node &n, ByteOffset at, ByteOffset eof) {
    FILE_BASIC_INFO info{};
    if (!GetFileInformationByHandleEx(n.state->handle.value, FileBasicInfo, &info, sizeof(info))) {
        winfail("query sparse flag");
    }
    if (!(info.FileAttributes & FILE_ATTRIBUTE_SPARSE_FILE)) {
        return {at, eof};
    }
    FILE_ALLOCATED_RANGE_BUFFER query{}, answer{};
    query.FileOffset.QuadPart = NumberAccess::raw(at);
    query.Length.QuadPart = NumberAccess::raw(distance(at, eof));
    DWORD count{};
    if (!DeviceIoControl(n.state->handle.value, FSCTL_QUERY_ALLOCATED_RANGES, &query, sizeof(query),
                         &answer, sizeof(answer), &count, nullptr)) {
        auto err = GetLastError();
        if (err == ERROR_NOT_SUPPORTED || err == ERROR_INVALID_FUNCTION) {
            return {at, eof};
        }
        if (err != ERROR_MORE_DATA) {
            winfail("query allocated ranges", err);
        }
    }
    if (count == 0) {
        return {eof, eof};
    }
    require(count == sizeof(answer) && answer.FileOffset.QuadPart >= 0 &&
                answer.Length.QuadPart > 0,
            "invalid allocated range reply");
    auto start = ByteOffset::at(answer.FileOffset.QuadPart);
    return {std::max(at, start), std::min(eof, start + ByteCount::bytes(answer.Length.QuadPart))};
}

Inventory Native::inventory(const Node &n) {
    Inventory i;
    auto h = n.state->handle.value;
    FILE_BASIC_INFO b{};
    if (!GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof(b))) {
        winfail("file attributes");
    }
    i.fields["win.attributes"] = numeric_field<base::WireU32>(b.FileAttributes);
    for (auto [key, t] : {std::pair{"win.birth", b.CreationTime},
                          {"win.atime", b.LastAccessTime},
                          {"win.mtime", b.LastWriteTime},
                          {"win.ctime", b.ChangeTime}}) {
        i.fields[key] = numeric_field<base::WireU64>(filetime(t));
    }
    security(h, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
             "win.security", i);
    Handle audit{ReOpenFile(h, ACCESS_SYSTEM_SECURITY, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT)};
    security(audit.value != INVALID_HANDLE_VALUE ? audit.value : h, SACL_SECURITY_INFORMATION,
             "win.sacl", i);
    extended_attributes(h, i);
    if (n.kind == Kind::symlink) {

        Bytes raw(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
        DWORD used{};
        if (!DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, raw.data(),
                             static_cast<DWORD>(raw.size()), &used, nullptr)) {
            winfail("read symlink data");
        }
        raw.resize(used);
        require(used >= 20, "short symlink buffer");
        USHORT offset{}, length{};
        std::memcpy(&offset, raw.data() + 8, 2);
        std::memcpy(&length, raw.data() + 10, 2);
        require(offset % 2 == 0 && length % 2 == 0 && 20u + offset + length <= used,
                "invalid symlink target");
        std::wstring target(length / 2, L'\0');
        std::memcpy(target.data(), raw.data() + 20 + offset, length);
        if (target.starts_with(L"\\??\\UNC\\")) {
            target = LR"(\\)" + target.substr(8);
        } else if (target.starts_with(L"\\??\\")) {
            target = target.substr(4);
        }
        i.target = utf8(target);
        i.fields["win.reparse"] = std::move(raw);
    }
    if (n.kind == Kind::unsupported) {
        return i;
    }
    Bytes streams(4096);
    while (!GetFileInformationByHandleEx(h, FileStreamInfo, streams.data(),
                                         static_cast<DWORD>(streams.size()))) {
        auto error = GetLastError();
        if (error == ERROR_HANDLE_EOF) {
            return i;
        }
        if (error == ERROR_MORE_DATA || error == ERROR_INSUFFICIENT_BUFFER) {
            require(streams.size() < NumberAccess::raw(max_field), "stream inventory too large");
            streams.resize(streams.size() * 2);
            continue;
        }
        DWORD flags{};
        if (GetVolumeInformationByHandleW(h, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) &&
            !(flags & FILE_NAMED_STREAMS)) {
            return i;
        }
        if (error == ERROR_INVALID_PARAMETER || error == ERROR_ACCESS_DENIED ||
            error == ERROR_NOT_SUPPORTED || error == ERROR_INVALID_FUNCTION) {
            i.unknown_streams = true;
            return i;
        }
        winfail("stream inventory", error);
    }
    std::size_t at = 0;
    for (;;) {
        auto *item = reinterpret_cast<const FILE_STREAM_INFO *>(streams.data() + at);
        require(item->StreamNameLength % 2 == 0 &&
                    item->StreamNameLength <=
                        streams.size() - at - FIELD_OFFSET(FILE_STREAM_INFO, StreamName),
                "invalid stream name length");
        std::wstring_view s(item->StreamName, item->StreamNameLength / 2);
        if (!s.empty() && s != L"::$DATA") {
            require(s.starts_with(L":") && s.ends_with(L":$DATA") && s.size() > 7,
                    "unknown native stream type");
            auto f = utf8(s.substr(1, s.size() - 7));
            validate_name(f, platform(), true);
            i.streams.push_back(f);
        }
        if (!item->NextEntryOffset) {
            break;
        }
        require(item->NextEntryOffset % 8 == 0 &&
                    item->NextEntryOffset <= streams.size() - at - sizeof(FILE_STREAM_INFO),
                "invalid stream inventory");
        at += item->NextEntryOffset;
    }
    std::sort(i.streams.begin(), i.streams.end());
    return i;
}

Node Native::stream(const Node &n, const std::string &s, bool create) {
    if (s.empty()) {
        return n;
    }
    validate_name(s, platform(), true);
    auto path = fs::path(n.state->path.native() + L":" + wide(s, true));
    auto stream =
        opened(path, n.state->parent, GENERIC_READ | (create ? GENERIC_WRITE : 0), create);
    require(stream.identity == n.identity, "named stream owner changed");
    return stream;
}

Node Native::create(const Node &dir, const std::string &name, Kind kind) {
    validate_name(name, platform(), false);
    auto leaf = decode(name, platform());
    if (kind == Kind::directory) {
        return create_directory(dir, leaf, GENERIC_READ);
    }
    auto f = opened(dir.state->path / leaf, dir.state, GENERIC_READ | GENERIC_WRITE, true);
    DWORD bytes{};
    if (!DeviceIoControl(f.state->handle.value, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytes,
                         nullptr)) {
        auto err = GetLastError();
        if (err != ERROR_INVALID_FUNCTION && err != ERROR_NOT_SUPPORTED) {
            winfail("mark sparse", err);
        }
    }
    return f;
}

Node Native::create_staging(const Node &dir, const std::string &name) {
    validate_name(name, platform(), false);
    return create_directory(dir, decode(name, platform()), GENERIC_READ | DELETE);
}

void Native::symlink(const Node &dir, const std::string &n, const std::string &target,
                     bool directory) {
    if (!CreateSymbolicLinkW((dir.state->path / decode(n, platform())).c_str(),
                             wide(target, true).c_str(),
                             SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE |
                                 (directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0))) {
        winfail("create symbolic link");
    }
}

void Native::hardlink(const Node &dir, const std::string &n, const Node &src) {
    if (!CreateHardLinkW((dir.state->path / decode(n, platform())).c_str(), src.state->path.c_str(),
                         nullptr)) {
        winfail("create hard link");
    }
}

void Native::publish(const Node &dir, const std::string &temp, const Node &dest,
                     const std::string &n) {
    if (!MoveFileExW((dir.state->path / decode(temp, platform())).c_str(),
                     (dest.state->path / decode(n, platform())).c_str(), MOVEFILE_WRITE_THROUGH)) {
        winfail("publish without replace");
    }
}

namespace {
void mark_for_delete(const Node &node) {
    FILE_DISPOSITION_INFO disposition{TRUE};
    if (!SetFileInformationByHandle(node.state->handle.value, FileDispositionInfo, &disposition,
                                    sizeof(disposition))) {
        winfail("remove private staging entry");
    }
}
} // namespace

void Native::remove(const Node &dir, const std::string &n, Kind) {
    auto entry =
        opened(dir.state->path / decode(n, platform()), dir.state, DELETE | FILE_READ_ATTRIBUTES);
    mark_for_delete(entry);
}

void Native::remove_staging(const Node &stage) {
    mark_for_delete(stage);
}

void Native::sync(const Node &n) {
    if (n.kind == Kind::regular && !FlushFileBuffers(n.state->handle.value)) {
        winfail("flush file");
    }
}

bool Native::multiple_links(const Node &n) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(n.state->handle.value, &info)) {
        winfail("link count");
    }
    return info.nNumberOfLinks > 1;
}

ByteCount Native::length(const Node &n) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(n.state->handle.value, &size)) {
        winfail("file length");
    }
    return ByteCount::bytes(size.QuadPart);
}

ByteCount Native::alignment(const Node &n) {
    wchar_t root[MAX_PATH]{};
    DWORD sectors{}, bytes{}, free{}, total{};
    if (!GetVolumePathNameW(n.state->path.c_str(), root, MAX_PATH) ||
        !GetDiskFreeSpaceW(root, &sectors, &bytes, &free, &total)) {
        winfail("cluster geometry");
    }
    return ByteCount::bytes(std::uint64_t(sectors) * bytes);
}

namespace {
void seek(HANDLE h, ByteOffset at) {
    LARGE_INTEGER pos{};
    require(NumberAccess::raw(at) <= INT64_MAX, "offset too large");
    pos.QuadPart = static_cast<LONGLONG>(NumberAccess::raw(at));
    if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) {
        winfail("seek file");
    }
}
} // namespace

Bytes Native::read(const Node &n, ByteOffset at, ByteCount size) {
    auto h = n.state->handle.value;
    seek(h, at);
    Bytes b(static_cast<std::size_t>(NumberAccess::raw(size)));
    std::size_t done = 0;
    while (done < b.size()) {
        DWORD got{};
        if (!ReadFile(h, b.data() + done, static_cast<DWORD>(b.size() - done), &got, nullptr)) {
            winfail("read file");
        }
        require(got != 0, "unexpected EOF");
        done += got;
    }
    return b;
}

void Native::write(const Node &n, ByteOffset at, ByteView b) {
    auto h = n.state->handle.value;
    seek(h, at);
    while (!b.empty()) {
        DWORD done{};
        if (!WriteFile(h, b.data(), static_cast<DWORD>(b.size()), &done, nullptr)) {
            winfail("write file");
        }
        require(done != 0, "short write");
        b = b.subspan(done);
    }
}

void Native::resize(const Node &n, ByteCount size) {
    auto h = n.state->handle.value;
    seek(h, ByteOffset::at(NumberAccess::raw(size)));
    if (!SetEndOfFile(h)) {
        winfail("set EOF");
    }
}

Clone Native::clone(const Node &src, ByteOffset from, const Node &dst, ByteOffset to,
                    ByteCount size) {
    DUPLICATE_EXTENTS_DATA x{};
    x.FileHandle = src.state->handle.value;
    x.SourceFileOffset.QuadPart = NumberAccess::raw(from);
    x.TargetFileOffset.QuadPart = NumberAccess::raw(to);
    x.ByteCount.QuadPart = NumberAccess::raw(size);
    DWORD done{};
    if (DeviceIoControl(dst.state->handle.value, FSCTL_DUPLICATE_EXTENTS_TO_FILE, &x, sizeof(x),
                        nullptr, 0, &done, nullptr)) {
        return Clone::shared;
    }
    auto err = GetLastError();
    if (err == ERROR_NOT_SAME_DEVICE || err == ERROR_NOT_SUPPORTED ||
        err == ERROR_INVALID_FUNCTION || err == ERROR_INVALID_PARAMETER ||
        err == ERROR_TOO_MANY_LINKS) {
        return Clone::copy;
    }
    winfail("duplicate extents", err);
}

std::vector<std::string> Native::replay(const Node &n, const Fields &fields, Platform src,
                                        Fidelity) {
    std::vector<std::string> loss;
    if (src == platform()) {
        auto time = [&](const char *key) {
            FILETIME t{};
            auto it = fields.find(key);
            if (it != fields.end()) {
                auto value = field_number<base::WireU64>(it->second);
                t.dwLowDateTime = static_cast<DWORD>(value);
                t.dwHighDateTime = static_cast<DWORD>(value >> 32);
            }
            return t;
        };
        Handle attr{ReOpenFile(n.state->handle.value, FILE_WRITE_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT)};
        auto birth = time("win.birth"), access = time("win.atime"), modified = time("win.mtime");
        if (attr.value == INVALID_HANDLE_VALUE ||
            !SetFileTime(attr.value, &birth, &access, &modified)) {
            loss.push_back("timestamp replay unavailable");
        }
    }
    auto now = inventory(n);
    for (auto &[key, v] : fields) {
        auto i = now.fields.find(key);
        if (src != platform() || i == now.fields.end() || i->second != v) {
            loss.push_back(key + " retained in archive");
        }
    }
    return loss;
}
} // namespace gyldan::cowar
