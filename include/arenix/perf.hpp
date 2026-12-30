#pragma once

#include <cstdint>
#include <string>

namespace arenix {

struct PerfMetrics {
    bool available = false;
    std::string status = "restricted";
    std::uint64_t cycles = 0;
    std::uint64_t instructions = 0;
    std::uint64_t l1d_misses = 0;
    std::uint64_t llc_misses = 0;
    std::uint64_t branch_misses = 0;
    std::uint64_t dtlb_load_misses = 0;
    [[nodiscard]] double ipc() const noexcept {
        return cycles > 0 ? static_cast<double>(instructions) / static_cast<double>(cycles) : 0.0;
    }
};

/// Optional Linux perf_event_open hardware counter group (PERF_FORMAT_GROUP):
/// cycles, instructions (IPC), L1d/LLC/branch misses, and dTLB load misses.
/// Fails gracefully and reports "restricted" when perf_event_paranoid >= 3 without CAP_PERFMON.
class PerfCounterGroup {
public:
    static constexpr std::size_t kCounterCount = 6;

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
    int leader_fd_ = -1;
    int fds_[kCounterCount] = {-1, -1, -1, -1, -1, -1};
    std::uint64_t ids_[kCounterCount] = {0, 0, 0, 0, 0, 0};
    bool in_group_[kCounterCount] = {false, false, false, false, false, false};
    bool available_ = false;
    std::string status_;
};

/// Detects host perf_event availability without attempting privileged operations.
[[nodiscard]] std::string detect_perf_status();

}  // namespace arenix
