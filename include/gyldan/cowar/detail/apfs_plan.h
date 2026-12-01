#pragma once
#include "gyldan/cowar/archive.h"

namespace gyldan::cowar::detail {
inline const Stream &unnamed_stream(const Object &file) {
    auto found = std::ranges::find(file.streams, std::string{}, &Stream::name);
    require(found != file.streams.end(), "missing unnamed stream");
    return *found;
}

template <class IO> bool clone_back_shape(const Reader<IO> &reader, const Stream &stream) {
    const auto b = reader.payload_base;
    const auto e = ByteOffset::zero() + stream.size;
    if (stream.size <= b || e + b > reader.manifest_at ||
        NumberAccess::raw(stream.size) % NumberAccess::raw(reader.page) ||
        stream.pages.size() != NumberAccess::raw(stream.size) / NumberAccess::raw(reader.page)) {
        return false;
    }
    auto at = ByteOffset::zero();
    for (const auto &ref : stream.pages) {
        auto &unit = reader.manifest.units[ref.unit.value];
        auto slot = at < ByteOffset::zero() + b ? e + distance(ByteOffset::zero(), at) : at;
        if (ref.logical != at || unit.offset != slot || unit.size != reader.page) {
            return false;
        }
        at = at + reader.page;
    }
    return true;
}

struct BranchEdge {
    std::size_t from, to;
    ByteCount cost;
};

// Minimum directed branching with a scratch root. Contract all selected cycles,
// then expand each cycle by keeping its incoming crossing edge and other choices.
inline std::vector<std::size_t> branch_edges(std::size_t vertices, std::size_t root,
                                             const std::vector<BranchEdge> &edges) {
    constexpr auto unset = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> chosen(vertices, unset);
    for (std::size_t index = 0; index < edges.size(); ++index) {
        const auto &edge = edges[index];
        if (edge.to != root &&
            (chosen[edge.to] == unset || edge.cost < edges[chosen[edge.to]].cost)) {
            chosen[edge.to] = index;
        }
    }
    std::vector<std::size_t> component(vertices, unset), seen(vertices, unset);
    std::size_t cycles = 0;
    for (std::size_t start = 0; start < vertices; ++start) {
        auto at = start;
        while (at != root && component[at] == unset && seen[at] != start) {
            seen[at] = start;
            require(chosen[at] != unset, "restore plan vertex has no incoming edge");
            at = edges[chosen[at]].from;
        }
        if (at != root && component[at] == unset) {
            for (auto member = at;;) {
                component[member] = cycles;
                member = edges[chosen[member]].from;
                if (member == at) {
                    break;
                }
            }
            ++cycles;
        }
    }
    if (!cycles) {
        return chosen;
    }
    auto groups = cycles;
    for (auto &group : component) {
        if (group == unset) {
            group = groups++;
        }
    }
    std::vector<BranchEdge> contracted;
    std::vector<std::size_t> original;
    for (std::size_t index = 0; index < edges.size(); ++index) {
        const auto &edge = edges[index];
        const auto from = component[edge.from], to = component[edge.to];
        if (from != to && edge.to != root) {
            auto reduced = distance(ByteOffset::zero() + edges[chosen[edge.to]].cost,
                                    ByteOffset::zero() + edge.cost);
            contracted.push_back({from, to, reduced});
            original.push_back(index);
        }
    }
    auto within = branch_edges(groups, component[root], contracted);
    for (std::size_t group = 0; group < groups; ++group) {
        if (group != component[root]) {
            auto edge = original[within[group]];
            chosen[edges[edge].to] = edge;
        }
    }
    return chosen;
}

struct RestoreStep {
    ObjectId object;
    std::optional<ObjectId> parent;
    bool from_archive = false;
};

using GroupContent = std::vector<std::pair<ByteOffset, std::uint32_t>>;
using FileGroups = std::map<ByteOffset, GroupContent>;

inline FileGroups mapped_groups(const Stream &stream, ByteCount granule) {
    FileGroups groups;
    const auto width = NumberAccess::raw(granule);
    for (const auto &ref : stream.pages) {
        const auto at = NumberAccess::raw(ref.logical);
        groups[ByteOffset::at(at - at % width)].emplace_back(ref.logical, ref.unit.value);
    }
    return groups;
}

inline ByteCount peer_cost(const FileGroups &parent, const FileGroups &child, ByteCount eof,
                           ByteCount parent_eof, ByteCount granule) {
    auto bytes = granule; // Charge one granule for clone setup and namespace work.
    const auto end = ByteOffset::zero() + eof;
    for (const auto &[offset, content] : child) {
        auto here = parent.find(offset);
        const auto touches_eof =
            parent_eof != eof && ((offset < end && end < offset + granule) ||
                                  (offset < ByteOffset::zero() + parent_eof &&
                                   ByteOffset::zero() + parent_eof < offset + granule));
        if (here == parent.end() || here->second != content || touches_eof) {
            bytes = bytes + granule;
        }
    }
    for (const auto &[offset, content] : parent) {
        if (offset >= end) {
            break;
        }
        if (!child.contains(offset)) {
            bytes = bytes + granule; // Data may need punching out of a retained hole.
        }
    }
    return bytes;
}

template <class IO>
std::vector<RestoreStep> plan_restore(const Reader<IO> &reader, const std::vector<ObjectId> &files,
                                      std::optional<ByteCount> granularity) {
    constexpr std::size_t max_vertices = 128, max_references = 32768;
    constexpr std::size_t max_candidates = 1024, max_bucket_fanout = 8;
    constexpr std::size_t scratch_root = 0;
    std::vector<RestoreStep> steps;
    steps.reserve(files.size());
    if (!granularity) {
        for (auto id : files) {
            steps.push_back({id, {}, false});
        }
        return steps;
    }
    const auto granule = std::max(reader.page, *granularity);
    auto stream = [&](ObjectId id) -> const Stream & {
        return unnamed_stream(reader.manifest.objects[id.value]);
    };
    auto archive_candidate = [&](ObjectId id) {
        return stream(id).size > reader.payload_base + granule &&
               clone_back_shape(reader, stream(id));
    };
    std::size_t references = 0;
    for (auto id : files) {
        references += stream(id).pages.size();
    }
    if (files.size() > max_vertices || references > max_references) {
        for (auto id : files) {
            steps.push_back({id, {}, archive_candidate(id)});
        }
        return steps;
    }

    std::vector<FileGroups> groups;
    std::vector<BranchEdge> edges;
    std::vector<bool> from_archive(files.size());
    std::vector<ByteCount> scratch_costs;
    std::map<GroupContent, std::vector<std::size_t>> buckets;
    std::set<std::pair<std::size_t, std::size_t>> pairs;
    for (std::size_t index = 0; index < files.size(); ++index) {
        const auto &file = stream(files[index]);
        auto &map = groups.emplace_back(mapped_groups(file, granule));
        const auto scratch = ByteCount::bytes(map.size() * NumberAccess::raw(granule));
        const auto eof_cost = NumberAccess::raw(file.size) % NumberAccess::raw(granule) != 0
                                  ? granule
                                  : ByteCount::zero();
        const auto clone_back = reader.payload_base + granule + eof_cost;
        scratch_costs.push_back(scratch);
        from_archive[index] = clone_back < scratch && archive_candidate(files[index]);
        edges.push_back({scratch_root, index + 1, from_archive[index] ? clone_back : scratch});
        for (const auto &[offset, content] : map) {
            if (pairs.size() >= max_candidates) {
                break;
            }
            auto &bucket = buckets[content];
            if (bucket.size() >= max_bucket_fanout) {
                continue;
            }
            for (auto previous : bucket) {
                if (pairs.size() >= max_candidates) {
                    break;
                }
                pairs.emplace(previous, index);
            }
            bucket.push_back(index);
        }
    }
    for (const auto &[left, right] : pairs) {
        for (const auto &[parent, child] : {std::pair(left, right), std::pair(right, left)}) {
            auto cost = peer_cost(groups[parent], groups[child], stream(files[child]).size,
                                  stream(files[parent]).size, granule);
            if (cost < scratch_costs[child]) {
                edges.push_back({parent + 1, child + 1, cost});
            }
        }
    }
    auto chosen = branch_edges(files.size() + 1, scratch_root, edges);
    std::vector<bool> emitted(files.size());
    auto emit = [&](auto &self, std::size_t index) -> void {
        if (emitted[index]) {
            return;
        }
        auto parent = edges[chosen[index + 1]].from;
        if (parent != scratch_root) {
            self(self, parent - 1);
        }
        emitted[index] = true;
        steps.push_back({files[index],
                         parent == scratch_root ? std::nullopt : std::optional(files[parent - 1]),
                         parent == scratch_root && from_archive[index]});
    };
    for (std::size_t index = 0; index < files.size(); ++index) {
        emit(emit, index);
    }
    return steps;
}
} // namespace gyldan::cowar::detail
