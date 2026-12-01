#include "cli.h"

int main(int argc, char **argv) {
    return gyldan::cowar::main_args({argv + 1, argv + argc});
}
