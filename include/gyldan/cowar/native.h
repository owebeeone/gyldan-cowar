#pragma once
#include "gyldan/cowar/model.h"

namespace gyldan::cowar {
struct NativeState;

struct Node {
    std::shared_ptr<NativeState> state;
    Kind kind;
    std::string identity;
};

struct Inventory {
    Fields fields;
    std::vector<std::string> streams, losses;
    std::string target;
    bool unknown_streams = false;
};

enum class AllocationCoverage { complete, incomplete };

struct Native {
    static Platform platform();
    static Node root(const fs::path &path);
    static Node child(const Node &dir, const std::string &name);
    static Node lock_writer(const Node &dir, const std::string &name);
    static std::vector<std::string> names(const Node &dir);
    static std::optional<std::string> reparse_tag(const Node &node);
    static std::pair<ByteOffset, ByteOffset> data_range(const Node &file, ByteOffset at,
                                                        ByteOffset eof);
    static Inventory inventory(const Node &node);
    static std::vector<std::string> replay(const Node &node, const Fields &fields, Platform source,
                                           Fidelity policy);
    static Node create(const Node &dir, const std::string &name, Kind kind);
    static Node create_staging(const Node &dir, const std::string &name);
    static Node stream(const Node &file, const std::string &name, bool create);
    static void symlink(const Node &dir, const std::string &name, const std::string &target,
                        bool directory_hint);
    static void hardlink(const Node &dir, const std::string &name, const Node &source);
    static void publish(const Node &dir, const std::string &temp, const Node &dest,
                        const std::string &name);
    static void remove(const Node &dir, const std::string &name, Kind kind);
    static void remove_staging(const Node &stage);
    static void sync(const Node &node);
    static bool multiple_links(const Node &file);
    static ByteCount length(const Node &file);
    static ByteCount alignment(const Node &file);
    static Bytes read(const Node &file, ByteOffset offset, ByteCount size);
    static void write(const Node &file, ByteOffset offset, ByteView data);
    static void resize(const Node &file, ByteCount size);
    static Clone clone(const Node &src, ByteOffset from, const Node &dest, ByteOffset to,
                       ByteCount size);
    static std::optional<ByteCount> whole_clone_granularity(const Node &directory);
    static std::optional<Node> whole_clone(const Node &src, const Node &directory,
                                           const std::string &name);
    static AllocationCoverage allocation_coverage(const Node &file, ByteOffset from, ByteOffset to);
    static bool punch_hole(const Node &file, ByteOffset from, ByteCount size);
    static std::string name(const fs::path &path);
    static fs::path decode(const std::string &name, Platform source);
    static void validate_name(const std::string &name, Platform source, bool stream);
    static std::string link_target(const std::string &target, Platform source);
};
} // namespace gyldan::cowar
