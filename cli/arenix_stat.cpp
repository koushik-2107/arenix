#include "arenix/perf.hpp"
#include "arenix/region.hpp"
#include "arenix/telemetry.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory_resource>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

volatile std::sig_atomic_t g_stop = 0;

void handle_signal(int /*sig*/) {
    g_stop = 1;
}

template <typename T>
inline void do_not_optimize(T const& value) {
    asm volatile("" : : "r,m"(value) : "memory");
}

struct SnapshotView {
    std::string label = "demo";
    std::string workload = "mixed";
    std::string policy = "geometric2x";
    double arenix_alloc_ns = 0.0;
    double arenix_reset_ns = 0.0;
    double arenix_throughput_m = 0.0;
    double malloc_alloc_ns = 0.0;
    double pmr_alloc_ns = 0.0;
    arenix::Stats stats{};
    std::vector<arenix::BlockSnapshot> blocks;
    std::string perf_note = "unavailable";
};

std::string format_bytes(std::size_t bytes) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1);
    if (bytes >= 1024ULL * 1024ULL) {
        oss << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << " MiB";
    } else if (bytes >= 1024ULL) {
        const double kib = static_cast<double>(bytes) / 1024.0;
        if (kib >= 1023.95) {
            oss << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << " MiB";
        } else {
            oss << kib << " KiB";
        }
    } else {
        oss << bytes << " B";
    }
    return oss.str();
}

std::string make_bar(double pct, int width = 10) {
    int filled = static_cast<int>((pct / 100.0) * width + 0.5);
    filled = std::clamp(filled, 0, width);
    return "[" + std::string(static_cast<std::size_t>(filled), '#') +
           std::string(static_cast<std::size_t>(width - filled), '.') + "]";
}

std::string pad_right(const std::string& s, std::size_t width) {
    if (s.size() >= width) {
        return s.substr(0, width);
    }
    return s + std::string(width - s.size(), ' ');
}

std::string detect_perf_note() {
    const std::string status = arenix::detect_perf_status();
    if (status.rfind("available", 0) == 0) {
        return "available";
    }
    const std::size_t eq = status.find('=');
    if (eq != std::string::npos) {
        const std::size_t end = status.find_first_of(";)", eq + 1);
        return "restricted (lvl=" + status.substr(eq + 1, end - (eq + 1)) + ")";
    }
    return "restricted";
}

bool parse_policy(const std::string& s, arenix::GrowthPolicy* out) {
    if (s == "none") {
        *out = arenix::GrowthPolicy::None;
        return true;
    }
    if (s == "fixed") {
        *out = arenix::GrowthPolicy::Fixed;
        return true;
    }
    if (s == "geometric2x") {
        *out = arenix::GrowthPolicy::Geometric2x;
        return true;
    }
    return false;
}

bool parse_size_arg(const char* raw, std::size_t min_val, std::size_t max_val, std::size_t* out) {
    if (!raw || raw[0] == '\0' || raw[0] == '-') {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long val = std::strtoull(raw, &end, 10);
    if (errno == ERANGE || end == raw || *end != '\0') {
        return false;
    }
    if (val < min_val || val > max_val) {
        return false;
    }
    *out = static_cast<std::size_t>(val);
    return true;
}

bool is_valid_workload(const std::string& s) {
    return s == "mixed" || s == "a";
}

SnapshotView run_workload(const std::string& workload,
                          arenix::GrowthPolicy policy,
                          std::size_t num_allocs,
                          std::size_t initial_cap,
                          std::size_t frame_index,
                          const std::string& publish_path) {
    using Clock = std::chrono::steady_clock;

    constexpr std::size_t kSizes[] = {16, 32, 48, 64, 128, 24};
    constexpr std::size_t kAligns[] = {8, 16, 8, 64, 32, 8};
    constexpr std::size_t kPatterns = 6;

    arenix::Region region(initial_cap, policy);

    // Exercise a realistic checkpoint + rollback phase on every run.
    auto cp = region.checkpoint();
    void* scratch = region.allocate(64 + (frame_index % 4) * 32, 16);
    do_not_optimize(scratch);
    (void)region.rollback(cp);

    const std::size_t frame_allocs =
        num_allocs + (frame_index == 0 ? 0 : ((frame_index * 7919) % std::max<std::size_t>(1, num_allocs / 2)));

    const auto t0 = Clock::now();
    for (std::size_t i = 0; i < frame_allocs; ++i) {
        const std::size_t sz =
            (workload == "a") ? 32 : kSizes[(i + frame_index) % kPatterns];
        const std::size_t al =
            (workload == "a") ? 16 : kAligns[(i + frame_index) % kPatterns];
        void* p = region.allocate(sz, al);
        do_not_optimize(p);
    }
    const auto t1 = Clock::now();

    const arenix::Stats snapshot = region.stats();
    std::array<arenix::BlockSnapshot, 64> raw_blocks{};
    const std::size_t bcount = region.snapshot_blocks(raw_blocks.data(), raw_blocks.size());

    // Baseline timings
    std::vector<void*> ptrs;
    ptrs.reserve(frame_allocs);
    const auto m0 = Clock::now();
    for (std::size_t i = 0; i < frame_allocs; ++i) {
        const std::size_t sz =
            (workload == "a") ? 32 : kSizes[(i + frame_index) % kPatterns];
        void* p = std::malloc(sz);
        do_not_optimize(p);
        ptrs.push_back(p);
    }
    for (void* p : ptrs) {
        std::free(p);
    }
    const auto m1 = Clock::now();

    std::pmr::monotonic_buffer_resource pmr_res(initial_cap);
    const auto p0 = Clock::now();
    for (std::size_t i = 0; i < frame_allocs; ++i) {
        const std::size_t sz =
            (workload == "a") ? 32 : kSizes[(i + frame_index) % kPatterns];
        const std::size_t al =
            (workload == "a") ? 16 : kAligns[(i + frame_index) % kPatterns];
        void* p = pmr_res.allocate(sz, al);
        do_not_optimize(p);
    }
    pmr_res.release();
    const auto p1 = Clock::now();

    const double alloc_total_ns =
        std::chrono::duration<double, std::nano>(t1 - t0).count();
    const double malloc_total_ns =
        std::chrono::duration<double, std::nano>(m1 - m0).count();
    const double pmr_total_ns =
        std::chrono::duration<double, std::nano>(p1 - p0).count();

    SnapshotView view;
    view.label = publish_path.empty() ? "arenix-stat" : "live-session";
    view.workload = workload;
    view.policy = arenix::to_string(policy);
    view.arenix_alloc_ns = alloc_total_ns / static_cast<double>(frame_allocs);
    view.arenix_throughput_m =
        alloc_total_ns > 0.0
            ? (static_cast<double>(frame_allocs) / (alloc_total_ns / 1e9)) / 1e6
            : 0.0;
    view.malloc_alloc_ns = malloc_total_ns / static_cast<double>(frame_allocs);
    view.pmr_alloc_ns = pmr_total_ns / static_cast<double>(frame_allocs);
    view.stats = snapshot;
    view.blocks.assign(raw_blocks.begin(), raw_blocks.begin() + static_cast<std::ptrdiff_t>(bcount));
    view.perf_note = detect_perf_note();

    // Publish live block map BEFORE reset so visual monitor sees real occupied blocks!
    if (!publish_path.empty()) {
        arenix::TelemetryMeta meta;
        meta.label = "arenix-live";
        meta.workload = workload;
        meta.alloc_ns = view.arenix_alloc_ns;
        meta.reset_ns = 0.0;
        meta.malloc_alloc_ns = view.malloc_alloc_ns;
        meta.pmr_alloc_ns = view.pmr_alloc_ns;
        meta.throughput_m = view.arenix_throughput_m;
        (void)arenix::write_telemetry_snapshot(region, publish_path, meta);
    }
    const auto r0 = Clock::now();
    region.reset();
    const auto r1 = Clock::now();
    view.arenix_reset_ns = std::chrono::duration<double, std::nano>(r1 - r0).count();

    return view;
}

std::string extract_json_number_str(const std::string& json, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    const auto pos = json.find(needle);
    if (pos == std::string::npos) return "0";
    const auto colon = json.find(':', pos + needle.size());
    if (colon == std::string::npos) return "0";
    const auto start = json.find_first_not_of(" \t\r\n", colon + 1);
    if (start == std::string::npos) return "0";
    const auto end = json.find_first_of(",}\r\n ", start);
    return json.substr(start, end - start);
}

std::string extract_json_string(const std::string& json, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    const auto pos = json.find(needle);
    if (pos == std::string::npos) return "";
    const auto colon = json.find(':', pos + needle.size());
    if (colon == std::string::npos) return "";
    const auto q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return "";
    const auto q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return json.substr(q1 + 1, q2 - q1 - 1);
}

bool load_snapshot_file(const std::string& path, SnapshotView& out) {
    if (path.empty() || path.find("..") != std::string::npos) {
        return false;
    }
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 512 * 1024) {
        return false;
    }
    std::ifstream in(path);
    if (!in.is_open()) {
        return false;
    }
    std::ostringstream oss;
    oss << in.rdbuf();
    const std::string text = oss.str();

    out.label = extract_json_string(text, "label");
    out.workload = extract_json_string(text, "workload");
    out.policy = extract_json_string(text, "growth_policy");
    if (out.policy.empty()) out.policy = "unknown";
    out.stats.initial_capacity = std::strtoull(extract_json_number_str(text, "initial_capacity").c_str(), nullptr, 10);
    out.stats.total_capacity = std::strtoull(extract_json_number_str(text, "total_capacity").c_str(), nullptr, 10);
    out.stats.used_bytes = std::strtoull(extract_json_number_str(text, "used_bytes").c_str(), nullptr, 10);
    out.stats.remaining_bytes = out.stats.total_capacity >= out.stats.used_bytes
                                    ? out.stats.total_capacity - out.stats.used_bytes
                                    : 0;
    out.stats.peak_bytes = std::strtoull(extract_json_number_str(text, "peak_bytes").c_str(), nullptr, 10);
    out.stats.alignment_padding = std::strtoull(extract_json_number_str(text, "alignment_padding").c_str(), nullptr, 10);
    out.stats.successful_allocations = std::strtoull(extract_json_number_str(text, "successful_allocations").c_str(), nullptr, 10);
    out.stats.failed_allocations = std::strtoull(extract_json_number_str(text, "failed_allocations").c_str(), nullptr, 10);
    out.stats.growth_events = std::strtoull(extract_json_number_str(text, "growth_events").c_str(), nullptr, 10);
    out.stats.active_blocks = std::strtoull(extract_json_number_str(text, "active_blocks").c_str(), nullptr, 10);
    out.stats.checkpoints_created = std::strtoull(extract_json_number_str(text, "checkpoints_created").c_str(), nullptr, 10);
    out.stats.rollbacks = std::strtoull(extract_json_number_str(text, "rollbacks").c_str(), nullptr, 10);
    out.arenix_alloc_ns = std::strtod(extract_json_number_str(text, "arenix_alloc_ns").c_str(), nullptr);
    if (out.arenix_alloc_ns == 0.0) {
        out.arenix_alloc_ns = std::strtod(extract_json_number_str(text, "alloc_ns").c_str(), nullptr);
    }
    out.arenix_reset_ns = std::strtod(extract_json_number_str(text, "arenix_reset_ns").c_str(), nullptr);
    if (out.arenix_reset_ns == 0.0) {
        out.arenix_reset_ns = std::strtod(extract_json_number_str(text, "reset_ns").c_str(), nullptr);
    }
    out.malloc_alloc_ns = std::strtod(extract_json_number_str(text, "malloc_alloc_ns").c_str(), nullptr);
    out.pmr_alloc_ns = std::strtod(extract_json_number_str(text, "pmr_alloc_ns").c_str(), nullptr);
    out.arenix_throughput_m = out.arenix_alloc_ns > 0.0 ? (1000.0 / out.arenix_alloc_ns) : 0.0;
    out.perf_note = detect_perf_note();
    return true;
}

void print_table(const SnapshotView& r, bool explain) {
    const auto& s = r.stats;
    const double util_pct =
        s.total_capacity > 0
            ? (100.0 * static_cast<double>(s.used_bytes) / static_cast<double>(s.total_capacity))
            : 0.0;
    const double pad_pct =
        s.used_bytes > 0
            ? (100.0 * static_cast<double>(s.alignment_padding) / static_cast<double>(s.used_bytes))
            : 0.0;
    const double malloc_speedup =
        r.arenix_alloc_ns > 0.0 ? (r.malloc_alloc_ns / r.arenix_alloc_ns) : 0.0;
    const double pmr_ratio =
        r.arenix_alloc_ns > 0.0 ? (r.pmr_alloc_ns / r.arenix_alloc_ns) : 0.0;

    auto fmt_dbl = [](double v, int prec = 1) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(prec) << v;
        return oss.str();
    };

    const std::string border =
        "+-----------------------------------------------------------------------------+";
    const std::string split =
        "|--------------------------------------+--------------------------------------|";

    std::cout << border << "\n";
    std::cout << "| " << pad_right("ARENIX-STAT v1.0", 28)
              << pad_right("Policy: " + r.policy, 24)
              << pad_right("Mode: Single-Thread", 23) << "|\n";
    std::cout << split << "\n";

    auto row = [&](const std::string& lkey, const std::string& lval,
                   const std::string& rkey, const std::string& rval) {
        std::cout << "| " << pad_right(lkey + ": " + lval, 37)
                  << "| " << pad_right(rkey + ": " + rval, 37) << "|\n";
    };

    row("Region Blocks    ", std::to_string(s.active_blocks) + " active",
        "Initial Capacity ", format_bytes(s.initial_capacity));
    row("Total Capacity   ", format_bytes(s.total_capacity),
        "Used / Peak      ", format_bytes(s.used_bytes) + " / " + format_bytes(s.peak_bytes));
    row("Remaining        ", format_bytes(s.remaining_bytes),
        "Utilization      ", fmt_dbl(util_pct) + "% " + make_bar(util_pct));
    row("Align Padding    ", format_bytes(s.alignment_padding) + " (" + fmt_dbl(pad_pct) + "%)",
        "Growth Events    ", std::to_string(s.growth_events));
    row("Requests (OK/Err)", std::to_string(s.successful_allocations) + " / " +
                                 std::to_string(s.failed_allocations),
        "Checkpts / Rollbk", std::to_string(s.checkpoints_created) + " / " +
                                 std::to_string(s.rollbacks));
    std::cout << split << "\n";
    row("Arenix Alloc(avg)", fmt_dbl(r.arenix_alloc_ns, 2) + " ns",
        "malloc+free (avg)", fmt_dbl(r.malloc_alloc_ns, 2) + " ns (" + fmt_dbl(malloc_speedup) + "x)");
    row("Region Reset     ", fmt_dbl(r.arenix_reset_ns, 1) + " ns",
        "std::pmr (avg)   ", fmt_dbl(r.pmr_alloc_ns, 2) + " ns (" + fmt_dbl(pmr_ratio) + "x)");
    row("Throughput       ", fmt_dbl(r.arenix_throughput_m, 1) + "M allocs/s",
        "Cache Miss (L1d) ", r.perf_note);
    std::cout << border << "\n";

    if (!r.blocks.empty()) {
        std::cout << "BLOCK MAP (" << r.blocks.size() << " blocks, 64B cache-line aligned)\n";
        for (std::size_t i = 0; i < r.blocks.size() && i < 8; ++i) {
            const auto& b = r.blocks[i];
            const double bpct = b.capacity > 0
                                    ? (100.0 * static_cast<double>(b.offset) / static_cast<double>(b.capacity))
                                    : 0.0;
            std::cout << "  B" << b.index << (b.is_current ? "*" : " ") << " "
                      << make_bar(bpct, 12) << " "
                      << std::setw(9) << format_bytes(b.offset) << " / "
                      << std::setw(9) << format_bytes(b.capacity)
                      << "  pad=" << format_bytes(b.alignment_padding)
                      << (b.is_oversized ? "  [OVERSIZED]" : "")
                      << "\n";
        }
        if (r.blocks.size() > 8) {
            std::cout << "  ... +" << (r.blocks.size() - 8) << " more block(s)\n";
        }
    }

    if (!explain) {
        return;
    }

    std::cout << "EXPLANATION\n";
    if (s.failed_allocations > 0) {
        std::cout << "  [CRIT]   " << s.failed_allocations
                  << " allocation(s) failed — increase initial capacity or enable growth.\n";
    } else if (util_pct >= 50.0) {
        std::cout << "  [OK]     Utilization is " << fmt_dbl(util_pct)
                  << "% with 0 failed allocations.\n";
    } else {
        std::cout << "  [INFO]   Utilization is " << fmt_dbl(util_pct)
                  << "% — spare headroom remains from geometric growth.\n";
    }

    if (pad_pct > 5.0) {
        std::cout << "  [WARN]   Alignment padding is " << fmt_dbl(pad_pct) << "% ("
                  << format_bytes(s.alignment_padding)
                  << ") — group similarly aligned objects to reduce wasted bytes.\n";
    } else {
        std::cout << "  [OK]     Alignment padding is low (" << fmt_dbl(pad_pct) << "%).\n";
    }

    if (s.growth_events > 0) {
        std::cout << "  [TIP]    " << s.growth_events << " growth event(s) occurred ("
                  << format_bytes(s.initial_capacity) << " -> "
                  << format_bytes(s.total_capacity) << "). Starting near "
                  << format_bytes(s.peak_bytes) << " keeps this workload in 1 block.\n";
    }

    if (r.malloc_alloc_ns > 0.0) {
        if (r.arenix_alloc_ns < r.malloc_alloc_ns) {
            std::cout << "  [COMPARE] Arenix is " << fmt_dbl(malloc_speedup)
                      << "x faster than malloc+free and " << fmt_dbl(pmr_ratio)
                      << "x relative to std::pmr::monotonic_buffer_resource.\n";
        } else {
            std::cout << "  [COMPARE] Arenix did not beat malloc+free on this run ("
                      << fmt_dbl(r.arenix_alloc_ns, 2) << " ns vs "
                      << fmt_dbl(r.malloc_alloc_ns, 2) << " ns).\n";
        }
    }
}

void print_json(const SnapshotView& r) {
    const auto& s = r.stats;
    std::cout << std::fixed << std::setprecision(2)
              << "{\n"
              << "  \"growth_policy\": \"" << r.policy << "\",\n"
              << "  \"initial_capacity\": " << s.initial_capacity << ",\n"
              << "  \"total_capacity\": " << s.total_capacity << ",\n"
              << "  \"used_bytes\": " << s.used_bytes << ",\n"
              << "  \"peak_bytes\": " << s.peak_bytes << ",\n"
              << "  \"alignment_padding\": " << s.alignment_padding << ",\n"
              << "  \"active_blocks\": " << s.active_blocks << ",\n"
              << "  \"growth_events\": " << s.growth_events << ",\n"
              << "  \"successful_allocations\": " << s.successful_allocations << ",\n"
              << "  \"failed_allocations\": " << s.failed_allocations << ",\n"
              << "  \"checkpoints_created\": " << s.checkpoints_created << ",\n"
              << "  \"rollbacks\": " << s.rollbacks << ",\n"
              << "  \"arenix_alloc_ns\": " << r.arenix_alloc_ns << ",\n"
              << "  \"arenix_reset_ns\": " << r.arenix_reset_ns << ",\n"
              << "  \"malloc_alloc_ns\": " << r.malloc_alloc_ns << ",\n"
              << "  \"pmr_alloc_ns\": " << r.pmr_alloc_ns << "\n"
              << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    bool explain = false;
    bool json = false;
    bool watch = false;
    bool quiet = false;
    bool exit_with_parent = false;
    const pid_t start_ppid = ::getppid();
    std::size_t num_allocs = 100000;
    std::size_t initial_cap = 65536;
    std::size_t interval_ms = 500;
    std::size_t max_frames = 0;  // 0 = infinite in --watch mode
    std::string workload = "mixed";
    std::string policy_str = "geometric2x";
    std::string from_path;
    std::string publish_path;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--explain") == 0) {
            explain = true;
        } else if (std::strcmp(argv[i], "--json") == 0) {
            json = true;
        } else if (std::strcmp(argv[i], "--watch") == 0) {
            watch = true;
        } else if (std::strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        } else if (std::strcmp(argv[i], "--exit-with-parent") == 0) {
            exit_with_parent = true;
        } else if (std::strcmp(argv[i], "--demo") == 0) {
            // default mode
        } else if (std::strcmp(argv[i], "--allocs") == 0 && i + 1 < argc) {
            if (!parse_size_arg(argv[++i], 100, 2000000, &num_allocs)) {
                std::cerr << "Invalid --allocs value (expected integer in 100..2000000): " << argv[i] << "\n";
                return 2;
            }
        } else if (std::strcmp(argv[i], "--capacity") == 0 && i + 1 < argc) {
            if (!parse_size_arg(argv[++i], 256, 268435456, &initial_cap)) {
                std::cerr << "Invalid --capacity value (expected integer in 256..268435456): " << argv[i] << "\n";
                return 2;
            }
        } else if (std::strcmp(argv[i], "--interval") == 0 && i + 1 < argc) {
            if (!parse_size_arg(argv[++i], 100, 10000, &interval_ms)) {
                std::cerr << "Invalid --interval value (expected integer in 100..10000 ms): " << argv[i] << "\n";
                return 2;
            }
        } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            if (!parse_size_arg(argv[++i], 0, 10000000, &max_frames)) {
                std::cerr << "Invalid --frames value (expected integer >= 0): " << argv[i] << "\n";
                return 2;
            }
        } else if (std::strcmp(argv[i], "--workload") == 0 && i + 1 < argc) {
            workload = argv[++i];
        } else if (std::strcmp(argv[i], "--policy") == 0 && i + 1 < argc) {
            policy_str = argv[++i];
        } else if (std::strcmp(argv[i], "--from") == 0 && i + 1 < argc) {
            from_path = argv[++i];
        } else if (std::strcmp(argv[i], "--publish") == 0 && i + 1 < argc) {
            publish_path = argv[++i];
        } else if (std::strcmp(argv[i], "--help") == 0) {
            std::cout << "Usage: arenix-stat [--demo] [--workload mixed|a] [--policy none|fixed|geometric2x]\n"
                      << "                   [--allocs N] [--capacity B] [--explain] [--json]\n"
                      << "                   [--watch [--interval MS] [--frames N]] [--quiet]\n"
                      << "                   [--from SNAPSHOT.json] [--publish SNAPSHOT.json]\n";
            return 0;
        } else {
            std::cerr << "Unknown or incomplete argument: " << argv[i] << "\n";
            return 2;
        }
    }

    arenix::GrowthPolicy policy = arenix::GrowthPolicy::Geometric2x;
    if (!parse_policy(policy_str, &policy)) {
        std::cerr << "Invalid policy: " << policy_str
                  << " (expected none|fixed|geometric2x)\n";
        return 2;
    }
    if (!is_valid_workload(workload)) {
        std::cerr << "Invalid workload: " << workload
                  << " (expected mixed|a)\n";
        return 2;
    }

    if (!from_path.empty()) {
        std::size_t frame = 0;
        do {
            SnapshotView view;
            if (!load_snapshot_file(from_path, view)) {
                std::cerr << "Failed to load snapshot: " << from_path << "\n";
                return 1;
            }
            if (watch && !json && !quiet) {
                std::cout << "\033[H\033[J";
            }
            if (json) {
                print_json(view);
            } else if (!quiet) {
                print_table(view, explain);
            }
            ++frame;
            if (max_frames > 0 && frame >= max_frames) {
                break;
            }
            if (watch && !g_stop) {
                std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
            }
        } while (watch && !g_stop);
        return 0;
    }

    std::size_t frame = 0;
    do {
        SnapshotView view =
            run_workload(workload, policy, num_allocs, initial_cap, frame, publish_path);
        if (watch && !json && !quiet) {
            std::cout << "\033[H\033[J";
        }
        if (json) {
            print_json(view);
        } else if (!quiet) {
            print_table(view, explain);
        }
        ++frame;
        if (max_frames > 0 && frame >= max_frames) {
            break;
        }
        if (watch && !g_stop) {
            if (exit_with_parent && ::getppid() != start_ppid) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
        }
    } while (watch && !g_stop && (!exit_with_parent || ::getppid() == start_ppid));

    return 0;
}
