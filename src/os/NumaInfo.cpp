#include "os/NumaInfo.hpp"
#include <sstream>

#if defined(LB_HAVE_LIBNUMA)
#include <numa.h>
#include <sched.h>
#endif

namespace lb::os {

NumaTopology NumaInfo::query() {
    NumaTopology topo;
#if defined(LB_HAVE_LIBNUMA)
    if (numa_available() != -1) {
        topo.numa_available = true;
        topo.num_nodes = numa_max_node() + 1;
        topo.current_cpu_node = numa_node_of_cpu(sched_getcpu());
        std::ostringstream oss;
        oss << topo.num_nodes << " NUMA node(s) detected via libnuma; "
            << "the current thread is on node " << topo.current_cpu_node << ".";
        if (topo.num_nodes <= 1) {
            oss << " Single-socket/single-node host: NUMA-aware placement "
                   "has no effect here. See README Future Work for the "
                   "multi-socket methodology this code is written to support.";
        }
        topo.summary = oss.str();
        return topo;
    }
#endif
    topo.summary = "NUMA: unavailable on this build/host (libnuma missing at "
                   "build time, or numa_available() reported no NUMA "
                   "support at runtime). NUMA-aware allocation is skipped; "
                   "see README Future Work.";
    return topo;
}

} // namespace lb::os
