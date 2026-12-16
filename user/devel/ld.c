/* ld: front-end for the toolchain built into /bin/cc. */
#include "tool.h"

int main(int argc, char **argv)
{
    return run_tool("--ld", argc, argv);
}
