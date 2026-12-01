#include "gyldan/cowar/native.h"

namespace gyldan::cowar {
std::optional<ByteCount> Native::whole_clone_granularity(const Node &) {
    return {};
}

std::optional<Node> Native::whole_clone(const Node &, const Node &, const std::string &) {
    return {};
}

AllocationCoverage Native::allocation_coverage(const Node &, ByteOffset, ByteOffset) {
    return AllocationCoverage::incomplete;
}

bool Native::punch_hole(const Node &, ByteOffset, ByteCount) {
    return false;
}
} // namespace gyldan::cowar
