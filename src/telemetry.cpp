#include "arenix/perf.hpp"
#include "arenix/telemetry.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iomanip>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace arenix {

namespace {

std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char ch : in) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    std::ostringstream oss;
                    oss << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<int>(c);
                    out += oss.str();
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

bool ensure_private_dir(const std::string& dir) {
    struct stat st{};
    if (::lstat(dir.c_str(), &st) == 0) {
        if (!S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) {
            return false;
        }
        if (st.st_uid != ::geteuid()) {
            return false;
        }
        return ::chmod(dir.c_str(), 0700) == 0;
    }
    if (::mkdir(dir.c_str(), 0700) != 0) {
        return false;
    }
    return true;
}

bool write_all(int fd, const std::string& data) {
    std::size_t written = 0;
    while (written < data.size()) {
        const ssize_t n = ::write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace

std::string default_telemetry_dir() {
    std::ostringstream oss;
    oss << "/tmp/arenix-" << static_cast<unsigned long long>(::geteuid());
    std::string dir = oss.str();
    ensure_private_dir(dir);
    return dir;
}

bool write_telemetry_snapshot(const Region& region,
                              const std::string& file_path,
                              const TelemetryMeta& meta) {
    if (file_path.empty() || file_path.find("..") != std::string::npos) {
        return false;
    }

    const std::size_t slash = file_path.find_last_of('/');
    if (slash != std::string::npos) {
        const std::string parent = file_path.substr(0, slash);
        if (!parent.empty()) {
            // Only tighten/verify if it's our private dir; otherwise require parent exists.
            struct stat pst{};
            if (::lstat(parent.c_str(), &pst) != 0) {
                if (::mkdir(parent.c_str(), 0700) != 0) {
                    return false;
                }
            } else if (!S_ISDIR(pst.st_mode) || S_ISLNK(pst.st_mode)) {
                return false;
            }
        }
    }

    // Refuse writing over a symlink or directory target.
    struct stat tst{};
    if (::lstat(file_path.c_str(), &tst) == 0 && (S_ISLNK(tst.st_mode) || S_ISDIR(tst.st_mode))) {
        return false;
    }

    const Stats s = region.stats();
    const std::size_t expected_blocks = std::max<std::size_t>(s.active_blocks, 1);
    std::vector<BlockSnapshot> blocks(expected_blocks);
    const std::size_t block_count = region.snapshot_blocks(blocks.data(), blocks.size());
    const std::string perf_status = detect_perf_status();

    std::array<RegionEvent, Region::kMaxEvents> events{};
    const std::size_t event_count = region.snapshot_events(events.data(), events.size());

    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "{\n"
        << "  \"schema_version\": 1,\n"
        << "  \"pid\": " << static_cast<long long>(::getpid()) << ",\n"
        << "  \"timestamp_ms\": " << static_cast<long long>(now_ms) << ",\n"
        << "  \"label\": \"" << json_escape(meta.label) << "\",\n"
        << "  \"workload\": \"" << json_escape(meta.workload) << "\",\n"
        << "  \"growth_policy\": \"" << to_string(region.policy()) << "\",\n"
        << "  \"reset_policy\": \"" << to_string(region.reset_policy()) << "\",\n"
        << "  \"perf_status\": \"" << json_escape(perf_status) << "\",\n"
        << "  \"blocks_total\": " << s.active_blocks << ",\n"
        << "  \"blocks_truncated\": " << (block_count < s.active_blocks ? "true" : "false") << ",\n"
        << "  \"stats\": {\n"
        << "    \"initial_capacity\": " << s.initial_capacity << ",\n"
        << "    \"total_capacity\": " << s.total_capacity << ",\n"
        << "    \"used_bytes\": " << s.used_bytes << ",\n"
        << "    \"remaining_bytes\": " << s.remaining_bytes << ",\n"
        << "    \"peak_bytes\": " << s.peak_bytes << ",\n"
        << "    \"alignment_padding\": " << s.alignment_padding << ",\n"
        << "    \"allocation_requests\": " << s.allocation_requests << ",\n"
        << "    \"successful_allocations\": " << s.successful_allocations << ",\n"
        << "    \"failed_allocations\": " << s.failed_allocations << ",\n"
        << "    \"growth_events\": " << s.growth_events << ",\n"
        << "    \"active_blocks\": " << s.active_blocks << ",\n"
        << "    \"oversized_blocks\": " << s.oversized_blocks << ",\n"
        << "    \"released_blocks\": " << s.released_blocks << ",\n"
        << "    \"checkpoints_created\": " << s.checkpoints_created << ",\n"
        << "    \"rollbacks\": " << s.rollbacks << ",\n"
        << "    \"reset_count\": " << s.reset_count << "\n"
        << "  },\n"
        << "  \"metrics\": {\n"
        << "    \"alloc_ns\": " << meta.alloc_ns << ",\n"
        << "    \"reset_ns\": " << meta.reset_ns << ",\n"
        << "    \"malloc_alloc_ns\": " << meta.malloc_alloc_ns << ",\n"
        << "    \"pmr_alloc_ns\": " << meta.pmr_alloc_ns << ",\n"
        << "    \"throughput_m\": " << meta.throughput_m << "\n"
        << "  },\n"
        << "  \"blocks\": [\n";

    for (std::size_t i = 0; i < block_count; ++i) {
        const auto& b = blocks[i];
        oss << "    {\"index\": " << b.index
            << ", \"base_addr\": \"0x" << std::hex << b.base_addr << std::dec << "\""
            << ", \"capacity\": " << b.capacity
            << ", \"offset\": " << b.offset
            << ", \"padding\": " << b.alignment_padding
            << ", \"is_current\": " << (b.is_current ? "true" : "false")
            << ", \"is_oversized\": " << (b.is_oversized ? "true" : "false")
            << "}" << (i + 1 < block_count ? "," : "") << "\n";
    }
    oss << "  ],\n  \"events\": [\n";
    for (std::size_t i = 0; i < event_count; ++i) {
        const auto& e = events[i];
        oss << "    {\"seq\": " << e.seq
            << ", \"kind\": \"" << to_string(e.kind) << "\""
            << ", \"bytes\": " << e.bytes
            << ", \"blocks\": " << e.blocks
            << "}" << (i + 1 < event_count ? "," : "") << "\n";
    }
    oss << "  ]\n}\n";

    const std::string payload = oss.str();
    static std::atomic<std::uint64_t> tmp_seq{0};
    const std::string tmp_path =
        file_path + ".tmp." + std::to_string(::getpid()) + "." +
        std::to_string(tmp_seq.fetch_add(1, std::memory_order_relaxed));

    const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return false;
    }
    const bool ok = write_all(fd, payload) && (::fchmod(fd, 0600) == 0);
    const bool closed = (::close(fd) == 0);
    if (!ok || !closed) {
        ::unlink(tmp_path.c_str());
        return false;
    }
    if (::rename(tmp_path.c_str(), file_path.c_str()) != 0) {
        ::unlink(tmp_path.c_str());
        return false;
    }
    return true;
}

}  // namespace arenix
