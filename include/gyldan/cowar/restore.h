#pragma once
#include "gyldan/cowar/archive.h"
#include "gyldan/cowar/detail/apfs_plan.h"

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

namespace detail {
template <class IO>
void verify_restored_stream(const Reader<IO> &reader, const Stream &stream, const Node &file) {
    require(IO::length(file) == stream.size, "restored clone EOF differs");
    auto at = ByteOffset::zero();
    const auto eof = at + stream.size;
    auto check_gap = [&](ByteOffset limit) {
        while (at < limit) {
            auto [first, end] = IO::data_range(file, at, eof);
            require(first >= at && first <= end && end <= eof && end > at,
                    "invalid allocated range on restored clone");
            if (first >= limit) {
                at = limit;
                break;
            }
            at = first;
            auto actual = std::min(limit, end);
            while (at < actual) {
                auto bytes = std::min(batch_size, distance(at, actual));
                require(std::ranges::all_of(IO::read(file, at, bytes),
                                            [](auto byte) { return byte == 0; }),
                        "nonzero data in a restored clone gap");
                at = at + bytes;
            }
        }
    };
    for (const auto &ref : stream.pages) {
        check_gap(ref.logical);
        const auto &unit = reader.manifest.units[ref.unit.value];
        require(base::Sha256::of(IO::read(file, ref.logical, unit.size)) == unit.hash,
                "restored clone differs from verified content");
        at = ref.logical + unit.size;
    }
    check_gap(eof);
    IO::sync(file);
}

template <class IO>
std::optional<Node> clone_from_archive(const Reader<IO> &reader, const Stream &stream,
                                       const Node &parent, const std::string &name, Stats &stats) {
    // Shape has been proven by the planner. The reader's normal verification
    // does not compare the contents of distinct units with equal digests.
    std::map<Digest, std::vector<UnitId>> seen;
    for (const auto &ref : stream.pages) {
        auto &u = reader.manifest.units[ref.unit.value];
        auto &matches = seen[u.hash];
        for (auto id : matches) {
            if (reader.checked(reader.manifest.units[id.value]) == reader.checked(u)) {
                return {};
            }
        }
        matches.push_back(ref.unit);
    }
    auto result = IO::whole_clone(reader.archive, parent, name);
    if (!result) {
        return {};
    }
    const auto prefix_end = ByteOffset::zero() + reader.payload_base;
    if (IO::allocation_coverage(*result, prefix_end, ByteOffset::zero() + stream.size) !=
        AllocationCoverage::complete) {
        result.reset();
        IO::remove(parent, name, Kind::regular);
        return {};
    }
    IO::resize(*result, stream.size);
    for (const auto &ref : stream.pages) {
        if (ref.logical >= prefix_end) {
            break;
        }
        IO::write(*result, ref.logical, reader.checked(reader.manifest.units[ref.unit.value]));
    }
    verify_restored_stream<IO>(reader, stream, *result);
    auto bytes = distance(prefix_end, ByteOffset::zero() + stream.size);
    stats.clone_back = stats.clone_back + bytes;
    stats.cloned = stats.cloned + bytes;
    stats.copied = stats.copied + reader.payload_base;
    return result;
}

template <class IO>
std::optional<Node> clone_from_peer(const Reader<IO> &reader, const Node &peer,
                                    const Stream &peer_stream, const Stream &stream,
                                    const Node &parent, const std::string &name, Stats &stats) {
    auto result = IO::whole_clone(peer, parent, name);
    if (!result) {
        return {};
    }
    IO::resize(*result, stream.size);
    const auto eof = ByteOffset::zero() + stream.size;
    auto source = peer_stream.pages.begin();
    auto clear_until = [&](ByteOffset stop) {
        while (source != peer_stream.pages.end() && source->logical < stop) {
            const auto start = source->logical;
            auto end = start;
            do {
                end = end + std::min(reader.page, distance(end, eof));
                ++source;
            } while (end < stop && source != peer_stream.pages.end() && source->logical == end);
            if (!IO::punch_hole(*result, start, distance(start, end))) {
                return false;
            }
        }
        return true;
    };
    auto shared = ByteCount::zero(), copied = ByteCount::zero();
    auto patch = [&] {
        for (const auto &ref : stream.pages) {
            if (!clear_until(ref.logical)) {
                return false;
            }
            const auto &unit = reader.manifest.units[ref.unit.value];
            if (source != peer_stream.pages.end() && source->logical == ref.logical) {
                if (source->unit.value == ref.unit.value) {
                    shared = shared + unit.size;
                    ++source;
                    continue;
                }
                ++source;
            }
            IO::write(*result, ref.logical, reader.checked(unit));
            copied = copied + unit.size;
        }
        return clear_until(eof);
    };
    if (!patch()) {
        result.reset();
        IO::remove(parent, name, Kind::regular);
        return {};
    }
    verify_restored_stream<IO>(reader, stream, *result);
    stats.peer_cloned = stats.peer_cloned + shared;
    stats.cloned = stats.cloned + shared;
    stats.copied = stats.copied + copied;
    return result;
}
} // namespace detail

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
        std::vector<ObjectId> files;
        std::set<std::uint32_t> cloned_files;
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
                continue;
            }
            locations[i] = {e.parent, native};
            if (obj.kind == Kind::symlink) {
                continue;
            }
            if (obj.kind == Kind::directory) {
                dirs[i] = IO::create(parent, native, obj.kind);
            } else {
                files.push_back(e.object);
            }
        }
        for (const auto &step :
             detail::plan_restore(reader, files, IO::whole_clone_granularity(root))) {
            const auto id = step.object;
            const auto &location = locations[id.value];
            const auto &parent = *dirs[location.parent.value];
            const auto &stream = detail::unnamed_stream(m.objects[id.value]);
            std::optional<Node> dst;
            if (step.parent) {
                auto peer = get(*step.parent);
                const auto &peer_stream = detail::unnamed_stream(m.objects[step.parent->value]);
                dst = detail::clone_from_peer<IO>(reader, peer, peer_stream, stream, parent,
                                                  location.name, stats);
            } else if (step.from_archive) {
                dst = detail::clone_from_archive<IO>(reader, stream, parent, location.name, stats);
            }
            if (!dst) {
                auto file = IO::create(parent, location.name, Kind::regular);
                restore_stream(reader, stream, file, stats);
            } else {
                cloned_files.insert(id.value);
            }
        }
        // All potential parents stay stream-neutral until every dependent
        // clone has completed. Staged targets contain only their own streams.
        for (auto id : files) {
            auto i = id.value;
            const auto &obj = m.objects[i];
            auto dst = get(id);
            std::vector<std::string> selected_streams;
            for (auto &s : obj.streams) {
                if (s.name.empty()) {
                    continue;
                }
                if (opt.omit_streams) {
                    losses.push_back("object " + std::to_string(i) + " omitted stream " + s.name);
                    continue;
                }
                restore_stream(reader, s, IO::stream(dst, s.name, true), stats);
                selected_streams.push_back(s.name);
            }
            if (cloned_files.contains(i)) {
                auto inventory = IO::inventory(dst);
                std::ranges::sort(selected_streams);
                std::ranges::sort(inventory.streams);
                require(!inventory.unknown_streams && inventory.streams == selected_streams,
                        "restored native stream inventory differs");
            }
        }
        std::set<std::uint32_t> linked;
        for (const auto &e : m.entries) {
            if (m.objects[e.object.value].kind != Kind::regular ||
                linked.insert(e.object.value).second) {
                continue;
            }
            auto first = get(e.object);
            auto &parent = *dirs[e.parent.value];
            auto native = IO::name(IO::decode(e.name, m.platform));
            IO::hardlink(parent, native, first);
            require(IO::child(parent, native).identity == first.identity,
                    "hard link was not preserved");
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
