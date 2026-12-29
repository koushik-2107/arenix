#pragma once

#include "arenix/region.hpp"

#include <cstddef>
#include <string>

namespace arenix {

struct TelemetryMeta {
    std::string label = "default";
    std::string workload = "custom";
    double alloc_ns = 0.0;
    double reset_ns = 0.0;
    double malloc_alloc_ns = 0.0;
    double pmr_alloc_ns = 0.0;
    double throughput_m = 0.0;
};

/// Returns the default user-private telemetry directory (e.g. /tmp/arenix-<uid>),
/// ensuring it exists with mode 0700 and is owned by the current user (not a symlink).
[[nodiscard]] std::string default_telemetry_dir();

/// Atomically writes a mode-0600 JSON telemetry snapshot of `region` to `file_path`
/// using O_NOFOLLOW + temp-file rename so local monitoring tools (arenix-stat --watch
/// or Arenix Studio) read consistent snapshots without risking cross-user exposure
/// or partial reads.
[[nodiscard]] bool write_telemetry_snapshot(const Region& region,
                                            const std::string& file_path,
                                            const TelemetryMeta& meta = {});

}  // namespace arenix
