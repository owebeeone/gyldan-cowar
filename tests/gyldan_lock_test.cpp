#include "gyldan/cowar/archive.h"
#include <fstream>
#include <gtest/gtest.h>

namespace c = gyldan::cowar;
namespace b = gyldan::base;

namespace {
struct LockObserver : c::Native {
    inline static c::Node directory;
    inline static std::vector<std::string> lock_names;
    inline static bool inject_failure = false, observed = false;

    static c::Bytes read(const c::Node &node, c::ByteOffset at, c::ByteCount count) {
        if (!observed && at == c::ByteOffset::zero() && count == c::min_page) {
            observed = true;
            for (const auto &name : lock_names) {
                EXPECT_THROW(c::Native::lock_writer(directory, name), std::exception);
            }
            if (inject_failure) {
                throw std::runtime_error("injected read failure after acquiring both writers");
            }
        }
        return c::Native::read(node, at, count);
    }
};

void sample(const c::fs::path &root, std::uint8_t unit) {
    c::Bytes bytes(4096, 0);
    std::array<std::uint8_t, 8> signature{0x89, 0x47, 0x59, 0x4c, 0x0d, 0x0a, 0x1a, 0x0a};
    std::ranges::copy(signature, bytes.begin());
    std::string kind = "journal ";
    std::ranges::copy(kind, bytes.begin() + 8);
    bytes[23] = 104;
    bytes[27] = 104;
    bytes[29] = 1;
    bytes[32] = 1;
    bytes[48] = unit;
    bytes[64] = unit;
    bytes[81] = 1;
    const auto sum = b::Crc32c::of(c::ByteView(bytes).first(100));
    b::write<b::WireU32>(bytes, c::ByteOffset::at(100), c::NumberAccess::raw(sum));
    // Use an arbitrary basename. Catalog identity comes from content.
    auto label = std::to_string(unit);
    std::ofstream output(root / label, std::ios::binary);
    output.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    output.close();
    std::string name =
        ".gyldan-01" + std::string(30, '0') + "-0" + label + std::string(30, '0') + "-writer.lock";
    std::ofstream(root / name).close();
    LockObserver::lock_names.push_back(name);
}

TEST(GyldanCapture, HoldsEveryDiscoveredUnitDuringReadsAndReleasesOnUnwind) {
    auto path = c::fs::temp_directory_path() / c::random_name();

    struct Cleanup {
        c::fs::path path;

        ~Cleanup() {
            std::error_code ec;
            c::fs::remove_all(path, ec);
        }
    } cleanup{path};

    auto tree = path / "tree";
    c::fs::create_directories(tree);
    LockObserver::lock_names.clear();
    sample(tree, 1);
    sample(tree, 2);
    LockObserver::directory = c::Native::root(tree);
    auto parent = c::Native::root(path);
    for (bool fail : {true, false}) {
        LockObserver::observed = false;
        LockObserver::inject_failure = fail;
        auto file = c::Native::create(parent, fail ? "fail" : "ok", c::Kind::regular);
        auto tails = c::Native::create(parent, fail ? "fail-tails" : "ok-tails", c::Kind::regular);
        c::Options options;
        c::Stats stats;
        c::Writer<LockObserver> writer(file, tails, c::min_page, stats, options, parent);
        if (fail) {
            EXPECT_THROW(writer.run(LockObserver::directory), std::runtime_error);
        } else {
            EXPECT_NO_THROW(writer.run(LockObserver::directory));
        }
        EXPECT_TRUE(LockObserver::observed);
        for (const auto &name : LockObserver::lock_names) {
            EXPECT_NO_THROW(c::Native::lock_writer(LockObserver::directory, name));
        }
    }
    LockObserver::directory = {};
}
} // namespace
