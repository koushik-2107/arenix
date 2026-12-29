#include "arenix/pmr.hpp"
#include "arenix/region.hpp"
#include "arenix/telemetry.hpp"

#include <iostream>
#include <string>
#include <vector>

struct Node {
    int id;
    double value;
};

int main() {
    // 1. Create a 64 KiB cache-line-aligned region.
    arenix::Region region(64 * 1024, arenix::GrowthPolicy::Geometric2x);

    // 2. Construct typed objects directly inside the region.
    Node* root = region.construct<Node>(Node{1, 3.14});
    if (!root) {
        std::cerr << "Allocation failed\n";
        return 1;
    }

    // 3. Use checkpoint/rollback for temporary scratch allocations.
    arenix::Checkpoint cp = region.checkpoint();
    auto* scratch = static_cast<int*>(region.allocate(1024 * sizeof(int), alignof(int)));
    if (scratch) {
        scratch[0] = 99;
    }
    region.rollback(cp);  // Reclaims scratch; `root` stays valid.

    // 4. Plug Arenix directly into standard C++ PMR containers.
    arenix::RegionResource pmr(region);
    std::pmr::vector<int> values(&pmr);
    for (int i = 0; i < 16; ++i) {
        values.push_back(i * i);
    }

    // 5. Optionally publish a private 0600 snapshot for arenix-stat / Arenix Studio.
    const std::string snap_path = arenix::default_telemetry_dir() + "/basic_example.json";
    arenix::TelemetryMeta meta;
    meta.label = "basic-example";
    meta.workload = "example";
    (void)arenix::write_telemetry_snapshot(region, snap_path, meta);

    const arenix::Stats st = region.stats();
    std::cout << "root=(" << root->id << "," << root->value << "), "
              << "pmr_items=" << values.size() << ", "
              << "used=" << st.used_bytes << " B, "
              << "blocks=" << st.active_blocks << ", "
              << "snapshot=" << snap_path << "\n";

    // 6. Bulk reclaim all objects in one step.
    region.reset();
    return 0;
}
