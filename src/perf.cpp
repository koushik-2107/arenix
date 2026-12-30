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

int open_perf_fd(std::uint32_t type,
                 std::uint64_t config,
                 int group_fd,
                 bool with_group_format,
                 std::uint64_t* out_id) noexcept {
    struct perf_event_attr pe{};
    pe.size = sizeof(pe);
    pe.type = type;
    pe.config = config;
    pe.disabled = (group_fd < 0) ? 1ULL : 0ULL;
    pe.exclude_kernel = 1;
    pe.exclude_hv = 1;
    if (with_group_format) {
        pe.read_format = PERF_FORMAT_GROUP | PERF_FORMAT_ID;
    }
    const long fd = ::syscall(SYS_perf_event_open, &pe, 0, -1, group_fd, 0);
    if (fd < 0) {
        return -1;
    }
    const int ifd = static_cast<int>(fd);
    if (out_id && with_group_format) {
        if (::ioctl(ifd, PERF_EVENT_IOC_ID, out_id) != 0) {
            *out_id = 0;
        }
    }
    return ifd;
}

std::uint64_t read_fd_u64(int fd) noexcept {
    if (fd < 0) {
        return 0;
    }
    std::uint64_t val = 0;
    const ssize_t n = ::read(fd, &val, sizeof(val));
    return n == static_cast<ssize_t>(sizeof(val)) ? val : 0;
}

struct PerfGroupRead {
    std::uint64_t nr = 0;
    struct Entry {
        std::uint64_t value = 0;
        std::uint64_t id = 0;
    } values[PerfCounterGroup::kCounterCount]{};
};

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
    if (status_.rfind("available", 0) != 0) {
        return;
    }

    const std::uint64_t l1d_cfg =
        static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_L1D) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_OP_READ) << 8) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_RESULT_MISS) << 16);
    const std::uint64_t llc_cfg =
        static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_LL) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_OP_READ) << 8) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_RESULT_MISS) << 16);
    const std::uint64_t dtlb_cfg =
        static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_DTLB) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_OP_READ) << 8) |
        (static_cast<std::uint64_t>(PERF_COUNT_HW_CACHE_RESULT_MISS) << 16);

    struct Spec {
        std::uint32_t type;
        std::uint64_t config;
    };
    const Spec specs[kCounterCount] = {
        {PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
        {PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
        {PERF_TYPE_HW_CACHE, l1d_cfg},
        {PERF_TYPE_HW_CACHE, llc_cfg},
        {PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES},
        {PERF_TYPE_HW_CACHE, dtlb_cfg},
    };

    for (std::size_t i = 0; i < kCounterCount; ++i) {
        if (leader_fd_ < 0) {
            fds_[i] = open_perf_fd(specs[i].type, specs[i].config, -1, true, &ids_[i]);
            if (fds_[i] >= 0) {
                leader_fd_ = fds_[i];
                in_group_[i] = true;
                available_ = true;
            }
            continue;
        }
        // Attach to leader for atomic single-read PERF_FORMAT_GROUP snapshots.
        fds_[i] = open_perf_fd(specs[i].type, specs[i].config, leader_fd_, true, &ids_[i]);
        if (fds_[i] >= 0) {
            in_group_[i] = true;
            continue;
        }
        // Hybrid P/E-core PMUs may reject mixing certain cache events into one group;
        // fall back cleanly to a standalone fd instead of dropping the metric.
        fds_[i] = open_perf_fd(specs[i].type, specs[i].config, -1, false, nullptr);
        if (fds_[i] >= 0) {
            available_ = true;
        }
    }

    if (!available_) {
        status_ = std::string("restricted (perf_event_open: ") + std::strerror(errno) + ")";
    }
#endif
}

PerfCounterGroup::~PerfCounterGroup() noexcept {
#if defined(__linux__)
    for (std::size_t i = 0; i < kCounterCount; ++i) {
        close_fd(fds_[i]);
    }
    leader_fd_ = -1;
#endif
}

void PerfCounterGroup::start() noexcept {
#if defined(__linux__)
    if (!available_) {
        return;
    }
    if (leader_fd_ >= 0) {
        (void)::ioctl(leader_fd_, PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP);
        (void)::ioctl(leader_fd_, PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
    }
    for (std::size_t i = 0; i < kCounterCount; ++i) {
        if (fds_[i] >= 0 && !in_group_[i]) {
            (void)::ioctl(fds_[i], PERF_EVENT_IOC_RESET, 0);
            (void)::ioctl(fds_[i], PERF_EVENT_IOC_ENABLE, 0);
        }
    }
#endif
}

void PerfCounterGroup::stop() noexcept {
#if defined(__linux__)
    if (!available_) {
        return;
    }
    if (leader_fd_ >= 0) {
        (void)::ioctl(leader_fd_, PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
    }
    for (std::size_t i = 0; i < kCounterCount; ++i) {
        if (fds_[i] >= 0 && !in_group_[i]) {
            (void)::ioctl(fds_[i], PERF_EVENT_IOC_DISABLE, 0);
        }
    }
#endif
}

PerfMetrics PerfCounterGroup::read() const noexcept {
    PerfMetrics m;
    m.available = available_;
    m.status = status_;
#if defined(__linux__)
    if (!available_) {
        return m;
    }
    std::uint64_t vals[kCounterCount] = {0, 0, 0, 0, 0, 0};
    if (leader_fd_ >= 0) {
        PerfGroupRead buf{};
        const ssize_t n = ::read(leader_fd_, &buf, sizeof(buf));
        if (n >= static_cast<ssize_t>(sizeof(std::uint64_t))) {
            const std::size_t max_entries =
                buf.nr < kCounterCount ? static_cast<std::size_t>(buf.nr) : kCounterCount;
            for (std::size_t e = 0; e < max_entries; ++e) {
                for (std::size_t slot = 0; slot < kCounterCount; ++slot) {
                    if (in_group_[slot] && ids_[slot] != 0 && buf.values[e].id == ids_[slot]) {
                        vals[slot] = buf.values[e].value;
                        break;
                    }
                }
            }
        }
    }
    for (std::size_t i = 0; i < kCounterCount; ++i) {
        if (fds_[i] >= 0 && !in_group_[i]) {
            vals[i] = read_fd_u64(fds_[i]);
        }
    }
    m.cycles = vals[0];
    m.instructions = vals[1];
    m.l1d_misses = vals[2];
    m.llc_misses = vals[3];
    m.branch_misses = vals[4];
    m.dtlb_load_misses = vals[5];
#endif
    return m;
}

}  // namespace arenix
