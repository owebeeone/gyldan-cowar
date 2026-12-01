#include "cli.h"

int wmain(int argc, wchar_t **argv) {
    return gyldan::cowar::main_args({argv + 1, argv + argc});
}
