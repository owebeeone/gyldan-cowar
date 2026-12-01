#include <gyldan/cowar/archive.h>

int main() {
    using namespace gyldan::cowar;
    auto root = Native::root(".");
    return root.kind == Kind::directory && wire::header(min_page, min_page).size() == 32 ? 0 : 1;
}
