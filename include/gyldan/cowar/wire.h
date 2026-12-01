#pragma once
#include "gyldan/cowar/model.h"

namespace gyldan::cowar::wire {
inline constexpr std::string_view signature = "COWAR001", end_signature = "COWEND01";
inline constexpr auto header_size = ByteCount::bytes(32), footer_size = ByteCount::bytes(64);

struct Encoder {
    Bytes data;

    void space(std::size_t n) const {
        require(n <= NumberAccess::raw(max_manifest) - data.size(), "manifest exceeds limit");
    }

    void put(ByteView bytes) {
        space(bytes.size());
        data.insert(data.end(), bytes.begin(), bytes.end());
    }

    template <base::WireTag T> void integer(typename T::type v) {
        space(sizeof(v));
        base::write<T>(data, ByteOffset::at(data.size()), v);
    }

    void count(std::size_t n) {
        require(n <= max_records, "record count exceeds limit");
        integer<base::WireU32>(static_cast<std::uint32_t>(n));
    }

    void field(ByteView bytes) {
        require(bytes.size() <= NumberAccess::raw(max_field), "field exceeds limit");
        integer<base::WireU32>(static_cast<std::uint32_t>(bytes.size()));
        put(bytes);
    }

    void string(std::string_view s) {
        field({reinterpret_cast<const std::uint8_t *>(s.data()), s.size()});
    }
};

struct Decoder {
    ByteView data;

    ByteView take(std::size_t n) {
        require(n <= data.size(), "truncated record");
        auto v = data.first(n);
        data = data.subspan(n);
        return v;
    }

    template <base::WireTag T> auto integer() {
        return base::read<T>(take(sizeof(typename T::type)), ByteOffset::zero());
    }

    std::uint32_t count() {
        auto n = integer<base::WireU32>();
        require(n <= max_records && n <= data.size(), "invalid record count");
        return n;
    }

    ByteView field() {
        auto n = integer<base::WireU32>();
        require(n <= NumberAccess::raw(max_field), "oversized field");
        return take(n);
    }

    std::string string() {
        auto v = field();
        return {v.begin(), v.end()};
    }
};

inline Bytes header(ByteCount page, ByteCount payload_start) {
    Encoder e;
    e.data.assign(signature.begin(), signature.end());
    for (auto n : {1u, 0u, static_cast<unsigned>(NumberAccess::raw(page)),
                   static_cast<unsigned>(NumberAccess::raw(payload_start)), 0u, 0u}) {
        e.integer<base::WireU32>(n);
    }
    return e.data;
}

struct Geometry {
    ByteCount page, payload_start;
};

inline Geometry read_header(ByteView bytes) {
    require(bytes.size() == 32 && std::equal(signature.begin(), signature.end(), bytes.begin()),
            "not a COWAR archive");
    Decoder d{bytes.subspan(8)};
    require(d.integer<base::WireU32>() == 1 && d.integer<base::WireU32>() == 0,
            "unsupported COWAR version");
    auto p = ByteCount::bytes(d.integer<base::WireU32>());
    valid_page(p);
    auto start = ByteCount::bytes(d.integer<base::WireU32>());
    valid_page(start);
    require(start >= p, "invalid payload alignment");
    require(std::ranges::all_of(d.data, [](auto v) { return v == 0; }),
            "unsupported COWAR feature or reserved bits");
    return {p, start};
}

inline Bytes encode(const Manifest &m) {
    Encoder e;
    e.integer<base::WireU32>(static_cast<unsigned>(m.platform));
    e.count(m.units.size());
    for (auto &u : m.units) {
        e.integer<base::WireU64>(NumberAccess::raw(u.offset));
        e.integer<base::WireU32>(static_cast<unsigned>(NumberAccess::raw(u.size)));
        e.put(u.hash);
    }
    e.count(m.objects.size());
    for (auto &o : m.objects) {
        e.integer<base::WireU32>(static_cast<unsigned>(o.kind));
        e.count(o.fields.size());
        for (auto &[key, value] : o.fields) {
            e.string(key);
            e.field(value);
        }
        e.string(o.target);
        e.count(o.streams.size());
        for (auto &s : o.streams) {
            e.string(s.name);
            e.integer<base::WireU64>(NumberAccess::raw(s.size));
            e.count(s.pages.size());
            for (auto &r : s.pages) {
                e.integer<base::WireU64>(NumberAccess::raw(r.logical));
                e.integer<base::WireU32>(r.unit.value);
            }
        }
    }
    e.count(m.entries.size());
    for (auto &n : m.entries) {
        e.integer<base::WireU32>(n.parent.value);
        e.integer<base::WireU32>(n.object.value);
        e.string(n.name);
    }
    e.count(m.exclusions.size());
    for (auto &pattern : m.exclusions) {
        e.string(pattern);
    }
    e.count(m.omissions.size());
    for (auto &item : m.omissions) {
        e.integer<base::WireU32>(item.parent.value);
        e.string(item.name);
        e.string(item.reason);
    }
    e.count(m.losses.size());
    for (auto &loss : m.losses) {
        e.string(loss);
    }
    return e.data;
}

inline Manifest decode(ByteView bytes, ByteCount page, ByteOffset manifest_start,
                       ByteOffset payload_start) {
    Decoder d{bytes};
    auto platform = d.integer<base::WireU32>();
    require(platform >= 1 && platform <= 3, "unknown name domain");
    Manifest m{static_cast<Platform>(platform)};
    std::vector<std::pair<ByteOffset, ByteCount>> ordered;
    for (auto n = d.count(); n > 0; --n) {
        Unit u{ByteOffset::at(d.integer<base::WireU64>()),
               ByteCount::bytes(d.integer<base::WireU32>()),
               {}};
        require(!u.size.is_zero() && u.size <= page, "invalid unit length");
        auto digest = d.take(u.hash.size());
        std::copy(digest.begin(), digest.end(), u.hash.begin());
        ordered.emplace_back(u.offset, u.size);
        m.units.push_back(u);
    }
    std::sort(ordered.begin(), ordered.end());
    auto cursor = payload_start;
    bool tails = false;
    for (auto [at, len] : ordered) {
        require(at == cursor, "noncanonical payload coverage");
        if (len != page) {
            tails = true;
        } else {
            require(!tails, "full unit after tails");
        }
        cursor = cursor + len;
    }
    require(cursor == manifest_start, "payload boundary mismatch");
    std::vector<bool> referenced(m.units.size());
    auto logical = ByteCount::zero();
    std::size_t refs = 0;
    for (auto n = d.count(); n > 0; --n) {
        auto k = d.integer<base::WireU32>();
        require(k >= 1 && k <= 3, "unknown node type");
        Object o{static_cast<Kind>(k)};
        for (auto fields = d.count(); fields > 0; --fields) {
            auto key = d.string();
            auto v = d.field();
            if (key == "posix.uid" || key == "posix.gid" || key == "posix.mode" ||
                key == "apple.flags" || key == "linux.flags" || key == "win.attributes") {
                require(v.size() == 4, "invalid numeric attribute");
            } else if (key == "win.birth" || key == "win.atime" || key == "win.mtime" ||
                       key == "win.ctime") {
                require(v.size() == 8, "invalid Windows time");
            } else if (key == "posix.atime" || key == "posix.mtime" || key == "posix.ctime" ||
                       key == "linux.birth" || key == "apple.birth") {
                require(v.size() == 12 &&
                            base::read<base::WireU32>(v, ByteOffset::at(8)) < 1000000000,
                        "invalid POSIX time");
            }
            require(!key.empty() && key.size() <= max_path && key.find('\0') == key.npos &&
                        o.fields.emplace(key, Bytes(v.begin(), v.end())).second,
                    "invalid metadata key");
        }
        o.target = d.string();
        require((o.kind == Kind::symlink) == !o.target.empty() && o.target.size() <= max_path &&
                    o.target.find('\0') == o.target.npos,
                "invalid symlink target");
        std::set<std::string> names;
        for (auto streams = d.count(); streams > 0; --streams) {
            Stream s{d.string(), ByteCount::bytes(d.integer<base::WireU64>())};
            require(o.kind == Kind::regular && (s.name.empty() || component(s.name)) &&
                        names.insert(s.name).second,
                    "invalid stream");
            logical = logical + s.size;
            require(logical <= max_logical, "logical size exceeds limit");
            ByteOffset end = ByteOffset::zero();
            for (auto maps = d.count(); maps > 0; --maps) {
                Reference r{ByteOffset::at(d.integer<base::WireU64>()),
                            {d.integer<base::WireU32>()}};
                require(++refs <= max_records && r.unit.value < m.units.size() &&
                            r.logical >= end &&
                            r.logical.is_aligned(base::Alignment::bytes(NumberAccess::raw(page))),
                        "invalid extent");
                const auto size = m.units[r.unit.value].size;
                end = r.logical + size;
                require(NumberAccess::raw(end) <= NumberAccess::raw(s.size) &&
                            (size == page || NumberAccess::raw(end) == NumberAccess::raw(s.size)),
                        "invalid extent end");
                referenced[r.unit.value] = true;
                s.pages.push_back(r);
            }
            o.streams.push_back(std::move(s));
        }
        require(o.kind != Kind::regular || names.contains(""), "missing main stream");
        m.objects.push_back(std::move(o));
    }
    require(std::ranges::find(referenced, false) == referenced.end(), "unused payload unit");
    require(!m.objects.empty() && m.objects.front().kind == Kind::directory, "missing root");
    std::vector<std::size_t> depth(m.objects.size()), path_lengths(m.objects.size());
    depth.front() = 1;
    ByteCount path_bytes = ByteCount::zero();
    std::set<std::pair<std::uint32_t, std::string>> paths;
    for (auto n = d.count(); n > 0; --n) {
        Entry e{{d.integer<base::WireU32>()}, {d.integer<base::WireU32>()}, d.string()};
        auto p = e.parent.value, i = e.object.value;
        require(p < m.objects.size() && i > 0 && i < m.objects.size() && depth[p] &&
                    m.objects[p].kind == Kind::directory && component(e.name) &&
                    paths.emplace(p, e.name).second,
                "invalid directory entry");
        require(!depth[i] || m.objects[i].kind == Kind::regular, "invalid extra link");
        depth[i] = depth[p] + 1;
        path_lengths[i] = path_lengths[p] + 1 + e.name.size();
        require(depth[i] <= max_depth && path_lengths[i] <= max_path, "path exceeds limit");
        path_bytes = path_bytes + ByteCount::bytes(path_lengths[i]);
        require(path_bytes <= max_manifest, "expanded paths exceed budget");
        m.entries.push_back(std::move(e));
    }
    require(std::ranges::find(depth, 0) == depth.end(), "unreachable object");
    for (auto n = d.count(); n > 0; --n) {
        m.exclusions.push_back(d.string());
    }
    for (auto n = d.count(); n > 0; --n) {
        auto id = d.integer<base::WireU32>();
        auto name = d.string();
        auto reason = d.string();
        require(id < m.objects.size() && m.objects[id].kind == Kind::directory && component(name) &&
                    !reason.empty() && paths.emplace(id, name).second,
                "invalid omitted entry");
        m.omissions.push_back({{id}, std::move(name), std::move(reason)});
    }
    for (auto n = d.count(); n > 0; --n) {
        m.losses.push_back(d.string());
    }
    require(d.data.empty(), "trailing manifest data");
    return m;
}

inline Bytes footer(ByteOffset start, ByteCount size) {
    Encoder e;
    e.data.assign(end_signature.begin(), end_signature.end());
    e.integer<base::WireU64>(NumberAccess::raw(start));
    e.integer<base::WireU64>(NumberAccess::raw(size));
    e.integer<base::WireU64>(NumberAccess::raw(start + size + footer_size));
    e.data.resize(64);
    return e.data;
}

inline Digest commitment(ByteView h, ByteView manifest, ByteView empty_footer) {
    base::Sha256 hash;
    hash.add(h);
    hash.add(manifest);
    hash.add(empty_footer);
    return hash.finish();
}
} // namespace gyldan::cowar::wire
