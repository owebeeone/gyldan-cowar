#pragma once
#include <gyldan/base/byte_codec.h>
#include <gyldan/base/sha256.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace gyldan::cowar {
using base::ByteCount;
using base::ByteOffset;
using base::Bytes;
using base::ByteView;
using base::NumberAccess;
using Digest = base::Sha256::Digest;
namespace fs = std::filesystem;

inline void require(bool condition, const std::string &message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

inline constexpr auto max_manifest = ByteCount::mebibytes(64);
inline constexpr auto max_field = ByteCount::mebibytes(8);
inline constexpr auto max_logical = ByteCount::bytes(16ULL << 40);
inline constexpr auto min_page = ByteCount::kibibytes(4);
inline constexpr auto max_page = ByteCount::mebibytes(1);
inline constexpr auto batch_size = ByteCount::mebibytes(4);
inline constexpr std::size_t max_records = 1'000'000;
inline constexpr std::size_t max_depth = 256;
inline constexpr std::size_t max_path = 32768;

inline void valid_page(ByteCount p) {
    require(p >= min_page && p <= max_page && std::has_single_bit(NumberAccess::raw(p)),
            "invalid archive page size");
}
enum class Platform : std::uint32_t { linux_fs = 1, windows_fs, apple_fs };
enum class Kind : std::uint32_t { directory = 1, regular, symlink, unsupported };
enum class Clone { shared, copy };
enum class Fidelity { safe, exact };
using Fields = std::map<std::string, Bytes>;

struct UnitId {
    std::uint32_t value;
};

struct ObjectId {
    std::uint32_t value;
};

struct Unit {
    ByteOffset offset;
    ByteCount size;
    Digest hash;
};

struct Reference {
    ByteOffset logical;
    UnitId unit;
};

struct Stream {
    std::string name;
    ByteCount size = ByteCount::zero();
    std::vector<Reference> pages;
};

struct Object {
    Kind kind;
    Fields fields;
    std::string target;
    std::vector<Stream> streams;
};

struct Entry {
    ObjectId parent, object;
    std::string name;
};

struct Omission {
    ObjectId parent;
    std::string name, reason;
};

struct Manifest {
    Platform platform;
    std::vector<Unit> units;
    std::vector<Object> objects;
    std::vector<Entry> entries;
    std::vector<std::string> losses, exclusions;
    std::vector<Omission> omissions;
};

struct Stats {
    ByteCount cloned = ByteCount::zero(), copied = ByteCount::zero();
    ByteCount seeded = ByteCount::zero(), clone_back = ByteCount::zero(),
              peer_cloned = ByteCount::zero();
};

inline bool component(std::string_view n) {
    return !n.empty() && n != "." && n != ".." && n.size() <= max_path && n.find('/') == n.npos &&
           n.find('\0') == n.npos;
}

inline std::string display(std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (unsigned char c : value) {
        if (c >= 32 && c < 127 && c != '\\') {
            result += static_cast<char>(c);
        } else {
            result += "\\x";
            result += hex[c >> 4];
            result += hex[c & 15];
        }
    }
    return result;
}

template <base::WireTag Tag> Bytes numeric_field(typename Tag::type v) {
    Bytes b;
    base::write<Tag>(b, ByteOffset::zero(), v);
    return b;
}

template <base::WireTag Tag> auto field_number(ByteView b) {
    require(b.size() == sizeof(typename Tag::type), "invalid numeric metadata");
    return base::read<Tag>(b, ByteOffset::zero());
}

struct StandardTraits {
    using digest = base::Sha256;

    static Digest bucket(ByteView bytes) {
        return digest::of(bytes);
    }
};
} // namespace gyldan::cowar
