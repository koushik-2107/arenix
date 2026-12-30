#include "arenix/perf.hpp"

#include <cstdint>
#include <fstream>
#include <string>

#if defined(__linux__)
#include <cerrno>
#include <cstring>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace arenix {

namespace {

#if defined(__linux__)
bool has_perf_capability() noexcept {
    if (::geteuid() == 0) {
        return true;
    }
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("CapEff:", 0) == 0) {
            std::uint64_t cap_eff = 0;
            std::string hex = line.substr(7);
            const std::size_t first = hex.find_first_not_of(" \t");
            if (first == std::string::npos) {
                return false;
            }
            try {
                cap_eff = std::stoull(hex.substr(first), nullptr, 16);
            } catch (...) {
                return false;
            }
            constexpr std::uint64_t kCapSysAdmin = 1ULL << 21;
            constexpr std::uint64_t kCapPerfmon = 1ULL << 38;
            return (cap_eff & (kCapSysAdmin | kCapPerfmon)) != 0;
        }
    }
    return false;
}

int open_perf_fd(std::uint32_t type, std::uint64_t config) noexcept {
    struct perf_event_attr pe{};
    pe.size = sizeof(pe);
    pe.type = type;
    pe.config = config;
    pe.disabled = 1;
    pe.exclude_kernel = 1;
    pe.exclude_hv = 1;
    const long fd = ::syscall(SYS_perf_event_open, &pe, 0, -1, -1, 0);
    return fd >= 0 ? static_cast<int>(fd) : -1;
}

std::uint64_t read_fd_u64(int fd) noexcept {
    if (fd < 0) {
        return 0;
    }
    std::uint64_t val = 0;
    const ssize_t n = ::read(fd, &val, sizeof(val));
    return n == static_cast<ssize_t>(sizeof(val)) ? val : 0;
}

void close_fd(int& fd) noexcept {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}
#endif

}  // namespace

std::string detect_perf_status() {
#if defined(__linux__)
    std::ifstream in("/proc/sys/kernel/perf_event_paranoid");
    if (!in.is_open()) {
        return "unavailable (perf_event_paranoid unreadable)";
    }
    int level = 99;
    if (!(in >> level)) {
        return "unavailable (invalid perf_event_paranoid)";
    }
    if (level >= 3 && !has_perf_capability()) {
        return "restricted (perf_event_paranoid=" + std::to_string(level) +
               "; requires CAP_PERFMON/root or level <= 2)";
    }
    return "available (perf_event_paranoid=" + std::to_string(level) + ")";
#else
    return "unsupported (non-Linux host)";
#endif
}

PerfCounterGroup::PerfCounterGroup() noexcept {
    status_ = detect_perf_status();
#if defined(__linux__)
    const std::uint64_t l1d_cfg =
        static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_L1D) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_OP_READ) << 8) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_RESULT_MISS) << 16);
    const std::uint64_t llc_cfg =
        static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_LL) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_OP_READ) << 8) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_RESULT_MISS) << 16);

    if (status_.rfind("available", 0) != 0) {
        return;
    }

    l1d_fd_ = open_perf_fd(PERF_TYPE_HW_CACHE, l1d_cfg);
    llc_fd_ = open_perf_fd(PERF_TYPE_HW_CACHE, llc_cfg);
    branch_fd_ = open_perf_fd(PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES);

    if (l1d_fd_ >= 0 || llc_fd_ >= 0 || branch_fd_ >= 0) {
        available_ = true;
    } else {
        status_ = std::string("restricted (perf_event_open: ") + std::strerror(errno) + ")";
    }
#endif
}

PerfCounterGroup::~PerfCounterGroup() noexcept {
#if defined(__linux__)
    close_fd(l1d_fd_);
    close_fd(llc_fd_);
    close_fd(branch_fd_);
#endif
}

void PerfCounterGroup::start() noexcept {
#if defined(__linux__)
    if (!available_) {
        return;
    }
    for (int fd : {l1d_fd_, llc_fd_, branch_fd_}) {
        if (fd >= 0) {
            (void)::ioctl(fd, PERF_EVENT_IOC_RESET, 0);
            (void)::ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);
        }
    }
#endif
}

void PerfCounterGroup::stop() noexcept {
#if defined(__linux__)
    if (!available_) {
        return;
    }
    for (int fd : {l1d_fd_, llc_fd_, branch_fd_}) {
        if (fd >= 0) {
            (void)::ioctl(fd, PERF_EVENT_IOC_DISABLE, 0);
        }
    }
#endif
}

PerfMetrics PerfCounterGroup::read() const noexcept {
    PerfMetrics m;
    m.available = available_;
    m.status = status_;
#if defined(__linux__)
    if (available_) {
        m.l1d_misses = read_fd_u64(l1d_fd_);
        m.llc_misses = read_fd_u64(llc_fd_);
        m.branch_misses = read_fd_u64(branch_fd_);
    }
#endif
    return m;
}

}  // namespace arenix
