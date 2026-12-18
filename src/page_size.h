#pragma once
#include "gyldan/cowar/archive.h"

namespace gyldan::cowar {
// Each stream has its own partial final page. Count references even when
// identical data could share a payload unit. Holes can only lower this bound.
class PageBudget {
    std::map<ByteCount, std::size_t> remaining_;

  public:
    explicit PageBudget(ByteCount alignment) {
        auto first = std::has_single_bit(NumberAccess::raw(alignment)) && alignment <= max_page
                         ? std::max(min_page, alignment)
                         : min_page;
        for (auto p = first; p <= max_page; p = p + p) {
            remaining_.emplace(p, max_records);
        }
    }

    void account(ByteCount length) {
        const auto bytes = NumberAccess::raw(length);
        for (auto it = remaining_.begin(); it != remaining_.end();) {
            const auto page = NumberAccess::raw(it->first);
            const auto count = bytes / page + (bytes % page != 0);
            if (count > it->second) {
                it = remaining_.erase(it);
            } else {
                it->second -= count;
                ++it;
            }
        }
    }

    ByteCount page() const {
        // Sparse streams can still fit. The writer checks actual usage.
        return remaining_.empty() ? max_page : remaining_.begin()->first;
    }
};

template <class IO>
ByteCount creation_page(const Node &root, const Options &options, ByteCount alignment) {
    if (options.page) {
        return *options.page;
    }
    PageBudget budget(alignment);
    std::set<std::string> seen;
    std::size_t depth = 0;
    std::size_t entries = 0;
    auto walk = [&](auto &visit, const Node &dir, const std::string &path) -> void {
        require(++depth <= max_depth, "input depth limit exceeded");
        require(seen.insert(dir.identity).second, "aliased or cyclic directory");
        for (const auto &name : IO::names(dir)) {
            if (budget.page() == max_page) {
                break;
            }
            const auto relative = path.empty() ? name : path + "/" + name;
            if (excluded(options, relative, name)) {
                continue;
            }
            require(++entries <= max_records, "too many entries");
            require(relative.size() <= max_path, "input path limit exceeded");
            auto child = IO::child(dir, name);
            if (child.kind == Kind::directory) {
                visit(visit, child, relative);
            } else if (child.kind == Kind::regular && seen.insert(child.identity).second) {
                budget.account(IO::length(child));
                if (!options.omit_streams) {
                    for (const auto &stream : IO::inventory(child).streams) {
                        require(component(stream), "invalid named stream");
                        budget.account(IO::length(IO::stream(child, stream, false)));
                    }
                }
            }
        }
        --depth;
    };
    walk(walk, root, "");
    return budget.page();
}
} // namespace gyldan::cowar
