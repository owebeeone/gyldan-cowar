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
