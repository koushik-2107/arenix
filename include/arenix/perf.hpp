#pragma once

#include <cstdint>
#include <string>

namespace arenix {

struct PerfMetrics {
    bool available = false;
    std::string status = "restricted";
    std::uint64_t l1d_misses = 0;
    std::uint64_t llc_misses = 0;
    std::uint64_t branch_misses = 0;
};

/// Optional Linux perf_event_open hardware counter group (L1d / LLC / branch misses).
/// Fails gracefully and reports "restricted" when perf_event_paranoid >= 3 without CAP_PERFMON.
class PerfCounterGroup {
public:
    PerfCounterGroup() noexcept;
    ~PerfCounterGroup() noexcept;

    PerfCounterGroup(const PerfCounterGroup&) = delete;
    PerfCounterGroup& operator=(const PerfCounterGroup&) = delete;

    [[nodiscard]] bool is_available() const noexcept { return available_; }
    [[nodiscard]] const std::string& status() const noexcept { return status_; }

    void start() noexcept;
    void stop() noexcept;
    [[nodiscard]] PerfMetrics read() const noexcept;

private:
    int l1d_fd_ = -1;
    int llc_fd_ = -1;
    int branch_fd_ = -1;
    bool available_ = false;
    std::string status_;
};

/// Detects host perf_event availability without attempting privileged operations.
[[nodiscard]] std::string detect_perf_status();

}  // namespace arenix
