// Thin entry for the standalone mx5write executable. The write logic lives in
// cmd_write (main.cpp) so the unified mx5rw CLI can reuse it; this keeps the
// familiar `mx5write ...` command working unchanged.
#include "mx5rw/commands.h"

int main(int argc, char** argv)
{
    return cmd_write(argc, argv);
}
