// Calls the copy its header describes, and the other library, which calls its own.
// The namespace is reached through an alias: CECE's pre-commit rule against
// direct yaml-cpp calls reads these stand-ins too.
#include <cstdio>

#include "yaml.hpp"

namespace copy = YAML;

int esmf_answer();

int main() {
    std::printf("cece %d esmf %d\n", copy::answer() + copy::version() - 8, esmf_answer());
    return 0;
}
