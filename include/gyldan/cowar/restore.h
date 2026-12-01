#pragma once
#include "gyldan/cowar/archive.h"

namespace gyldan::cowar {
template <class IO> std::string safe_target(const Object &o, Platform source, bool trusted) {
    auto target = IO::link_target(o.target, source);
    auto path = IO::decode(target, IO::platform());
    if (trusted) {
        return target;
    }
    require(!path.empty() && !path.has_root_path(), "unsafe absolute symlink target");
    for (const auto &part : path) {
        auto name = IO::name(part);
        require(component(name), "unsafe symlink component");
        IO::validate_name(name, IO::platform(), false);
    }
    return target;
}

template <class IO>
void restore_stream(const Reader<IO> &reader, const Stream &s, const Node &dst, Stats &stats) {
    IO::resize(dst, s.size);
    Bytes bytes;
    ByteOffset from = ByteOffset::zero(), to = ByteOffset::zero();
    auto flush = [&] {
        if (!bytes.empty()) {
            transfer<IO>(reader.archive, from, dst, to, bytes, stats);
            bytes.clear();
        }
    };
    for (auto &ref : s.pages) {
        auto &unit = reader.manifest.units[ref.unit.value];
        if (!bytes.empty() &&
            (unit.offset != from + ByteCount::bytes(bytes.size()) ||
             ref.logical != to + ByteCount::bytes(bytes.size()) ||
             bytes.size() + NumberAccess::raw(unit.size) > NumberAccess::raw(batch_size))) {
            flush();
        }
        auto observed = reader.checked(unit);
        if (bytes.empty()) {
            from = unit.offset;
            to = ref.logical;
        }
        bytes.insert(bytes.end(), observed.begin(), observed.end());
    }
    flush();
    require(IO::length(dst) == s.size, "restored EOF differs");
    IO::sync(dst);
}

template <class IO>
void restore(const Reader<IO> &reader, const Node &dest, const std::string &name,
             const Options &opt, Stats &stats, std::vector<std::string> &losses) {
    auto &m = reader.manifest;
    auto logical = ByteCount::zero();
    for (const auto &object : m.objects) {
        for (const auto &stream : object.streams) {
            logical = logical + stream.size;
            require(logical <= opt.output_limit, "extraction exceeds logical output budget");
        }
    }
    reader.verify();
    losses = m.losses;
    for (auto &item : m.omissions) {
        losses.push_back("omitted " + item.name + " under directory object " +
                         std::to_string(item.parent.value) + " (" + item.reason + ")");
    }
    require(opt.fidelity != Fidelity::exact || losses.empty(),
            "exact restore refused: archive records capture loss");
    for (auto &e : m.entries) {
        IO::validate_name(e.name, m.platform, false);
    }
    for (auto &o : m.objects) {
        if (o.kind == Kind::symlink) {
            safe_target<IO>(o, m.platform, opt.trusted_links);
        }
        for (auto &s : o.streams) {
            if (!s.name.empty() && !opt.omit_streams) {
                IO::validate_name(s.name, m.platform, true);
                require(
                    opt.allow_streams && (m.platform == IO::platform()),
                    "native stream replay requires a compatible target and --allow-native-streams");
            }
        }
    }
    staged<IO>(dest, name, [&](const Node &stage) {
        auto root = IO::create(stage, "result", Kind::directory);
        struct Location {
            ObjectId parent{};
            std::string name;
        };
        std::vector<Location> locations(m.objects.size());
        std::vector<std::optional<Node>> dirs(m.objects.size());
        dirs.front() = root;
        auto get = [&](ObjectId id) {
            if (dirs[id.value]) {
                return *dirs[id.value];
            }
            const auto &where = locations[id.value];
            return IO::child(*dirs[where.parent.value], where.name);
        };
        for (const auto &e : m.entries) {
            auto i = e.object.value;
            auto &obj = m.objects[i];
            auto &parent = *dirs[e.parent.value];
            auto native = IO::name(IO::decode(e.name, m.platform));
            if (!locations[i].name.empty()) {
                auto first = get(e.object);
                IO::hardlink(parent, native, first);
                require(IO::child(parent, native).identity == first.identity,
                        "hard link was not preserved");
                continue;
            }
            locations[i] = {e.parent, native};
            if (obj.kind == Kind::symlink) {
                continue;
            }
            auto dst = IO::create(parent, native, obj.kind);
            if (obj.kind == Kind::directory) {
                dirs[i] = dst;
                continue;
            }
            for (auto &s : obj.streams) {
                if (!s.name.empty() && opt.omit_streams) {
                    losses.push_back("object " + std::to_string(i) + " omitted stream " + s.name);
                    continue;
                }
                restore_stream(reader, s, IO::stream(dst, s.name, true), stats);
            }
        }
        for (const auto &e : m.entries) {
            auto &obj = m.objects[e.object.value];
            if (obj.kind == Kind::symlink) {
                bool dir = false;
                if (auto a = obj.fields.find("win.attributes"); a != obj.fields.end()) {
                    dir = (field_number<base::WireU32>(a->second) & 16u) != 0;
                }
                IO::symlink(*dirs[e.parent.value], locations[e.object.value].name,
                            safe_target<IO>(obj, m.platform, opt.trusted_links), dir);
            }
        }
        // Entry order puts parents before children even when object IDs are arbitrary.
        std::vector<ObjectId> order{{0}};
        std::set<std::uint32_t> seen{0};
        for (auto &e : m.entries) {
            if (seen.insert(e.object.value).second) {
                order.push_back(e.object);
            }
        }
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            auto id = *it;
            auto n = get(id);
            auto loss = IO::replay(n, m.objects[id.value].fields, m.platform, opt.fidelity);
            for (auto &l : loss) {
                require(opt.fidelity != Fidelity::exact, "exact restore refused: " + l);
                losses.push_back("object " + std::to_string(id.value) + " " + l);
            }
            if (n.kind == Kind::directory ||
                (n.kind == Kind::regular && IO::platform() != Platform::windows_fs)) {
                IO::sync(n);
            }
        }
    });
}
} // namespace gyldan::cowar
