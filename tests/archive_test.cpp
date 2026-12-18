#include "../src/cli.h"
#include <gtest/gtest.h>
#include <fstream>
namespace c = gyldan::cowar;

struct Temp {
    c::fs::path path = c::fs::temp_directory_path() / c::random_name();

    Temp() {
        c::fs::create_directory(path);
    }

    ~Temp() {
        std::error_code ec;
        c::fs::remove_all(path, ec);
    }
};

TEST(PageSizing, CountsPartialPagesSeparatelyAndCapsSparseEstimates) {
    c::PageBudget budget(c::min_page);
    const auto limit = c::max_records * c::NumberAccess::raw(c::min_page);
    budget.account(c::ByteCount::bytes(limit - 1));
    EXPECT_EQ(c::min_page, budget.page());
    budget.account(c::ByteCount::bytes(1));
    EXPECT_EQ(c::ByteCount::kibibytes(8), budget.page());
    budget.account(c::max_logical);
    EXPECT_EQ(c::max_page, budget.page());
}

TEST(PageSizing, RespectsOutputAlignmentAndIgnoresInvalidHints) {
    auto aligned = c::ByteCount::kibibytes(64);
    EXPECT_EQ(aligned, c::PageBudget(aligned).page());
    EXPECT_EQ(c::min_page, c::PageBudget(c::ByteCount::bytes(5000)).page());
    EXPECT_EQ(c::min_page, c::PageBudget(c::max_page + c::max_page).page());
}

struct SizingTree {
    static std::vector<std::string> names(const c::Node &dir) {
        if (dir.identity == "root") {
            return {"nested", "ignored"};
        }
        return {"file", "alias"};
    }

    static c::Node child(const c::Node &, const std::string &name) {
        if (name == "nested") {
            return {{}, c::Kind::directory, name};
        }
        return {{}, c::Kind::regular, name == "alias" ? "file" : name};
    }

    static c::Inventory inventory(const c::Node &) {
        c::Inventory info;
        info.streams.push_back("extra");
        return info;
    }

    static c::Node stream(const c::Node &, const std::string &name, bool) {
        return {{}, c::Kind::regular, name};
    }

    static c::ByteCount length(const c::Node &file) {
        if (file.identity == "ignored") {
            return c::ByteCount::mebibytes(22 * 1024);
        }
        return c::ByteCount::mebibytes(file.identity == "extra" ? 1024 : 3072);
    }
};

TEST(PageSizing, HonorsTreeSelectionNamedStreamsHardLinksAndOverride) {
    c::Node root{{}, c::Kind::directory, "root"};
    c::Options options;
    auto choose = [&] { return c::creation_page<SizingTree>(root, options, c::min_page); };
    EXPECT_EQ(c::ByteCount::kibibytes(32), choose());
    options.excludes.push_back("ignored");
    EXPECT_EQ(c::ByteCount::kibibytes(8), choose());
    options.omit_streams = true;
    EXPECT_EQ(c::min_page, choose());
    options.excludes.clear();
    options.page = c::min_page;
    EXPECT_EQ(c::min_page, choose());
}

struct Collide : c::StandardTraits {
    static c::Digest bucket(c::ByteView) {
        return {};
    }
};

TEST(Archive, UnequalCollisionPublishesAndRestoresBoth) {
    Temp t;
    auto tree = t.path / "tree";
    c::fs::create_directory(tree);
    auto write = [](auto p, std::string s) {
        std::ofstream out(p, std::ios::binary);
        out << s;
    };
    std::string a(4096, 'a'), b(4096, 'b');
    write(tree / "input", a + b + b + a);
    auto parent = c::Native::root(t.path);
    {
        auto file = c::Native::create(parent, "arc", c::Kind::regular);
        auto spool = c::Native::create(parent, "tails", c::Kind::regular);
        c::Options options;
        c::Stats stats;
        c::Writer<c::Native, Collide> writer(file, spool, c::min_page, stats, options, parent);
        // A distinct private staging identity is supplied to writer.
        auto m = writer.run(c::Native::root(tree));
        ASSERT_EQ(2u, m.units.size());
    }
    auto archive = c::Reader<c::Native>::open(c::Native::child(parent, "arc"));
    archive.verify();
    c::Stats stats;
    c::Options options;
    std::vector<std::string> losses;
    c::restore(archive, parent, "out", options, stats, losses);
    std::ifstream in(t.path / "out" / "input", std::ios::binary);
    std::string bytes{std::istreambuf_iterator<char>(in), {}};
    EXPECT_EQ(a + b + b + a, bytes);
}

TEST(Archive, StagingFailureCleansUpNestedEntries) {
    Temp t;
    c::fs::create_directory(t.path / "existing");
    auto parent = c::Native::root(t.path);
    auto fail = [](const c::Node &stage) {
        auto nested = c::Native::create(stage, "nested", c::Kind::directory);
        c::Native::create(nested, "file", c::Kind::regular);
        throw std::runtime_error("injected staging failure");
    };

    EXPECT_THROW(c::staged<c::Native>(parent, "archive", fail), std::runtime_error);
    EXPECT_EQ(c::Native::names(parent), (std::vector<std::string>{"existing"}));
}

#ifndef _WIN32
TEST(Archive, SharedOutputParentRequiresStickyBit) {
    Temp t;
    using c::fs::perms;
    auto parent = c::Native::root(t.path);
    auto create_result = [](const c::Node &stage) {
        c::Native::create(stage, "result", c::Kind::regular);
    };
    auto shared = perms::owner_all | perms::group_all;

    c::fs::permissions(t.path, shared);
    EXPECT_THROW(c::staged<c::Native>(parent, "archive", create_result), std::runtime_error);
    EXPECT_TRUE(c::Native::names(parent).empty());

    c::fs::permissions(t.path, shared | perms::sticky_bit);
    EXPECT_NO_THROW(c::staged<c::Native>(parent, "archive", create_result));
    EXPECT_EQ(c::Native::names(parent), (std::vector<std::string>{"archive"}));
}
#endif

struct FakeRange {
    inline static c::Bytes source, dest;
    inline static std::vector<std::array<std::uint64_t, 3>> calls;
    inline static c::Clone answer = c::Clone::shared;
    inline static bool fail = false;

    static c::ByteCount alignment(const c::Node &) {
        return c::ByteCount::kibibytes(64);
    }

    static c::Bytes read(const c::Node &, c::ByteOffset off, c::ByteCount len) {
        auto p = dest.begin() + c::NumberAccess::raw(off);
        return {p, p + c::NumberAccess::raw(len)};
    }

    static void write(const c::Node &, c::ByteOffset at, c::ByteView bytes) {
        std::copy(bytes.begin(), bytes.end(), dest.begin() + c::NumberAccess::raw(at));
    }

    static c::Clone clone(const c::Node &, c::ByteOffset f, const c::Node &, c::ByteOffset t,
                          c::ByteCount n) {
        calls.push_back(
            {c::NumberAccess::raw(f), c::NumberAccess::raw(t), c::NumberAccess::raw(n)});
        if (fail) {
            throw std::runtime_error("device I/O failed");
        }
        if (answer == c::Clone::shared) {
            std::copy_n(source.begin() + c::NumberAccess::raw(f), c::NumberAccess::raw(n),
                        dest.begin() + c::NumberAccess::raw(t));
        }
        return answer;
    }
};

TEST(Ranges, CloneAlignedInteriorAndCopyRemainder) {
    using F = FakeRange;
    F::source.assign(256 * 1024, 7);
    F::dest.assign(F::source.size(), 0);
    c::Node node{};
    auto at = c::ByteOffset::at(4096);
    auto bytes = c::ByteView(F::source).subspan(4096, 160 * 1024);
    for (auto route : {c::Clone::shared, c::Clone::copy}) {
        F::calls.clear();
        F::answer = route;
        c::Stats s;
        c::transfer<F>(node, at, node, at, bytes, s);
        ASSERT_EQ(F::calls.size(), 1u);
        EXPECT_EQ(F::calls.front(), (std::array<std::uint64_t, 3>{65536, 65536, 65536}));
        EXPECT_EQ(c::NumberAccess::raw(s.cloned), route == c::Clone::shared ? 65536u : 0u);
    }
    F::fail = true;
    c::Stats s;
    EXPECT_THROW(c::transfer<F>(node, at, node, at, bytes, s), std::runtime_error);
    F::fail = false;
    F::calls.clear();
    c::transfer<F>(node, at, node, c::ByteOffset::zero(), bytes, s);
    EXPECT_TRUE(F::calls.empty());
}

TEST(Wire, GoldenEmptyTree) {
    c::Manifest m{c::Platform::linux_fs};
    m.objects.push_back({c::Kind::directory, {}, {}, {}});
    auto bytes = c::wire::encode(m);
    c::Bytes expected(44);
    expected[3] = 1;
    expected[11] = 1;
    expected[15] = 1;
    EXPECT_EQ(expected, bytes);
    const auto start = c::ByteOffset::at(4096);
    auto actual = c::wire::decode(bytes, c::min_page, start, start);
    EXPECT_EQ(actual.objects.size(), 1u);
    bytes.push_back(1);
    EXPECT_THROW(c::wire::decode(bytes, c::min_page, start, start), std::runtime_error);
}

TEST(ApfsPlan, DirectedCostsSelectChainDespitePreferredEdgeCycle) {
    using Edge = c::detail::BranchEdge;
    auto bytes = c::ByteCount::bytes;
    const std::vector<Edge> edges{{0, 1, bytes(5)}, {0, 2, bytes(10)}, {0, 3, bytes(16)},
                                  {1, 2, bytes(6)}, {2, 1, bytes(6)},  {2, 3, bytes(4)},
                                  {3, 2, bytes(4)}, {1, 3, bytes(12)}};
    auto incoming = c::detail::branch_edges(4, 0, edges);
    EXPECT_EQ(edges[incoming[1]].from, 0u);
    EXPECT_EQ(edges[incoming[2]].from, 1u);
    EXPECT_EQ(edges[incoming[3]].from, 2u);
}

struct FakeWholeClone : c::Native {
    inline static std::string last_clone;
    inline static bool lose_allocation = false, fail = false;

    static std::optional<c::ByteCount> whole_clone_granularity(const c::Node &) {
        return c::ByteCount::kibibytes(16);
    }

    static c::ByteCount alignment(const c::Node &) {
        return c::min_page;
    }

    static c::AllocationCoverage allocation_coverage(const c::Node &file, c::ByteOffset,
                                                     c::ByteOffset) {
        return lose_allocation && file.identity == last_clone ? c::AllocationCoverage::incomplete
                                                              : c::AllocationCoverage::complete;
    }

    static std::optional<c::Node> whole_clone(const c::Node &source, const c::Node &parent,
                                              const std::string &name) {
        if (fail) {
            throw std::runtime_error("injected clone I/O error");
        }
        auto out = Native::create(parent, name, c::Kind::regular);
        const auto start = c::ByteOffset::zero();
        Native::write(out, start, Native::read(source, start, Native::length(source)));
        last_clone = out.identity;
        return out;
    }
};

TEST(ApfsPlacement, ChecksPrivateAllocationBeforeEditingInBothDirections) {
    using IO = FakeWholeClone;
    Temp t;
    auto tree = t.path / "tree";
    c::fs::create_directory(tree);
    std::string expected;
    for (char page = 1; page <= 32; ++page) {
        expected.append(4096, page);
    }
    std::ofstream(tree / "input", std::ios::binary) << expected;
    auto parent = IO::root(t.path);
    auto root = IO::root(tree);
    auto create = [&](const std::string &name, bool lose_allocation) {
        IO::last_clone.clear();
        IO::lose_allocation = lose_allocation;
        c::Stats stats;
        c::Options options;
        options.apfs_seed = true;
        c::staged<IO>(parent, name, [&](const c::Node &stage) {
            auto file = IO::create(stage, "result", c::Kind::regular);
            auto tails = IO::create(stage, "tails", c::Kind::regular);
            {
                c::Writer<IO> writer(std::move(file), tails, c::min_page, stats, options, stage);
                writer.run(root);
            }
            tails.state.reset();
            IO::remove(stage, "tails", c::Kind::regular);
        });
        EXPECT_FALSE(IO::last_clone.empty());
        return stats;
    };
    EXPECT_FALSE(create("seeded", false).seeded.is_zero());
    EXPECT_TRUE(create("ordinary", true).seeded.is_zero());
    auto reader = c::Reader<IO>::open(IO::child(parent, "seeded"));
    ASSERT_TRUE(c::detail::clone_back_shape(
        reader, c::detail::unnamed_stream(reader.manifest.objects.back())));
    for (auto lose_allocation : {false, true}) {
        IO::last_clone.clear();
        IO::lose_allocation = lose_allocation;
        auto name = lose_allocation ? "fallback" : "clone-back";
        c::Stats stats;
        std::vector<std::string> losses;
        c::restore(reader, parent, name, {}, stats, losses);
        EXPECT_FALSE(IO::last_clone.empty());
        EXPECT_EQ(lose_allocation, stats.clone_back.is_zero());
        std::ifstream in(t.path / name / "input", std::ios::binary);
        EXPECT_EQ(expected, (std::string{std::istreambuf_iterator<char>(in), {}}));
    }
    IO::fail = true;
    c::Stats stats;
    std::vector<std::string> losses;
    EXPECT_THROW(c::restore(reader, parent, "io-error", {}, stats, losses), std::runtime_error);
    EXPECT_FALSE(c::fs::exists(t.path / "io-error"));
    EXPECT_FALSE(std::ranges::any_of(IO::names(parent),
                                     [](const auto &name) { return name.starts_with(".cowar-"); }));
    IO::fail = false;
    IO::lose_allocation = false;
}
