#include "command_line.hpp"

#include <cstdio>
#include <cstring>

int main(int argc, char **argv)
{
    if (const auto result = runEditroomCommand(argc, argv))
        return *result;
    std::fputs("Editroom command line\n"
               "  editroom_cli --mcp [--mcp-port PORT]\n"
               "  editroom_cli --format-check OUTPUT_DIRECTORY MEDIA...\n"
               "  editroom_cli --check-for-updates [OPTIONS]\n", stdout);
    return argc == 1 || std::strcmp(argv[1], "--help") == 0 ? 0 : 2;
}
