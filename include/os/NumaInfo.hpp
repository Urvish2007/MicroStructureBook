#pragma once
#include <string>

// NumaInfo -- best-effort NUMA topology reporting.
//
// Gated on libnuma availability at build time (see CMakeLists.txt's
// LB_HAVE_LIBNUMA probe) and on runtime NUMA availability
// (numa_available()). This project's NUMA claim is deliberately modest:
// "detect and report topology, and measure cross-node access cost IF a
// multi-socket machine is available" -- not "assume one exists". On a
// single-socket machine, a container, or a host without libnuma, query()
// returns a clearly-labeled "unavailable" result instead of fabricating
// a multi-node story.
namespace lb::os {

struct NumaTopology {
    bool numa_available = false;
    int num_nodes = 0;
    int current_cpu_node = -1;
    std::string summary; // human-readable, ready to drop into the README
};

class NumaInfo {
public:
    static NumaTopology query();
};

} // namespace lb::os
