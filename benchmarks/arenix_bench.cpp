#include "arenix/perf.hpp"
#include "arenix/region.hpp"
#include "arenix/thread_local.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory_resource>
#include <numeric>
#include <sstream>
#include <string>
#include <sys/utsname.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifdef ARENIX_HAS_MIMALLOC
#include <mimalloc.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

template <typename T>
inline void do_not_optimize(T const& value) {
    asm volatile("" : : "r,m"(value) : "memory");
}

std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char ch : in) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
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

std::string detect_cpu_model() {
    std::ifstream in("/proc/cpuinfo");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("model name", 0) == 0) {
            const auto pos = line.find(':');
            if (pos != std::string::npos && pos + 1 < line.size()) {
                std::string val = line.substr(pos + 1);
                const auto first = val.find_first_not_of(" \t");
                return first == std::string::npos ? val : val.substr(first);
            }
        }
    }
    return "Unknown CPU";
}

std::string detect_os() {
    struct utsname u{};
    if (::uname(&u) == 0) {
        return std::string(u.sysname) + " " + u.release + " " + u.machine;
    }
    return "Unknown OS";
}

std::string detect_compiler() {
#if defined(__clang__)
    return std::string("Clang ") + __clang_version__;
#elif defined(__GNUC__)
    return std::string("GCC ") + __VERSION__;
#else
    return "Unknown C++ Compiler";
#endif
}

std::string detect_perf_status() {
    return arenix::detect_perf_status();
}

double percentile(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0.0;
    if (sorted.size() == 1) return sorted[0];
    const double idx = (p / 100.0) * static_cast<double>(sorted.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(std::floor(idx));
    const std::size_t hi = std::min(sorted.size() - 1, lo + 1);
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

struct Summary {
    double median = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;
    double min = 0.0;
    double max = 0.0;
    double mean = 0.0;
    double stddev = 0.0;
};

Summary summarize(std::vector<double> samples) {
    Summary s{};
    if (samples.empty()) {
        return s;
    }
    std::sort(samples.begin(), samples.end());
    s.min = samples.front();
    s.max = samples.back();
    s.median = percentile(samples, 50.0);
    s.p95 = percentile(samples, 95.0);
    s.p99 = percentile(samples, 99.0);
    const double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
    s.mean = sum / static_cast<double>(samples.size());
    double var = 0.0;
    for (double x : samples) {
        const double d = x - s.mean;
        var += d * d;
    }
    s.stddev = samples.size() > 1
                   ? std::sqrt(var / static_cast<double>(samples.size() - 1))
                   : 0.0;
    return s;
}

struct WorkloadSpec {
    std::string id;
    std::string name;
    std::string description;
};

const std::vector<WorkloadSpec>& all_workloads() {
    static const std::vector<WorkloadSpec> kSpecs = {
        {"a", "Allocation Heavy", "Repeated 32 B aligned allocations (batch allocation cost)"},
        {"b", "Short-Lived Objects", "10 rounds of allocations followed by bulk reset"},
        {"c", "Mixed-Size & Alignment", "Varying sizes (16..128 B) and alignments (8..64 B)"},
        {"d", "Bulk Reset", "Fill region and repeatedly measure constant-cost reset()"},
        {"e", "Checkpoint & Rollback", "Alternating base allocations with temporary checkpoint rollbacks"},
        {"f", "Capacity Growth", "Start small (4 KiB) and force repeated block growth"},
    };
    return kSpecs;
}

struct ScalingPoint {
    std::size_t threads = 1;
    double arenix_m_ops = 0.0;
    double arenix_ns = 0.0;
    double arenix_efficiency_pct = 100.0;
    double malloc_m_ops = 0.0;
    double malloc_ns = 0.0;
    double malloc_efficiency_pct = 100.0;
};

struct WorkloadResult {
    WorkloadSpec spec;
    std::size_t iterations = 0;
    std::size_t reps = 0;
    std::size_t initial_capacity = 0;
    std::string policy;
    Summary arenix_ns;
    Summary malloc_ns;
    Summary pmr_ns;
    double mimalloc_median_ns = 0.0;
    double jemalloc_median_ns = 0.0;
    double arenix_reset_ns_median = 0.0;
    double throughput_m = 0.0;
    double utilization_pct = 0.0;
    double padding_pct = 0.0;
    arenix::Stats stats{};
    arenix::PerfMetrics perf{};
    std::string winner;
};

std::vector<ScalingPoint> run_workload_g(std::size_t ops_per_thread,
                                         std::size_t initial_cap) {
    const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency());
    const std::size_t max_t = std::min<std::size_t>(8, hw);
    std::vector<std::size_t> counts;
    for (std::size_t t : {1UL, 2UL, 4UL, max_t}) {
        if (t <= max_t && (counts.empty() || counts.back() != t)) {
            counts.push_back(t);
        }
    }

    const std::size_t work = std::clamp<std::size_t>(ops_per_thread, 2000, 200000);
    const std::size_t slab_cap = std::max<std::size_t>(initial_cap, work * 32);

    auto measure_threads = [&](std::size_t num_threads, bool use_arenix) -> double {
        std::atomic<std::size_t> ready{0};
        std::atomic<bool> go{false};
        std::vector<std::thread> workers;
        workers.reserve(num_threads);
        std::chrono::steady_clock::time_point start_ts{};

        for (std::size_t tid = 0; tid < num_threads; ++tid) {
            workers.emplace_back([&, use_arenix]() {
                if (use_arenix) {
                    auto& reg = arenix::ThreadLocalRegion::current(slab_cap);
                    reg.reset();
                    ready.fetch_add(1, std::memory_order_release);
                    while (!go.load(std::memory_order_acquire)) {}
                    for (std::size_t i = 0; i < work; ++i) {
                        void* p = reg.allocate(32, 16);
                        do_not_optimize(p);
                    }
                    reg.reset();
                } else {
                    std::vector<void*> ptrs;
                    ptrs.reserve(work);
                    ready.fetch_add(1, std::memory_order_release);
                    while (!go.load(std::memory_order_acquire)) {}
                    for (std::size_t i = 0; i < work; ++i) {
                        void* p = std::malloc(32);
                        do_not_optimize(p);
                        ptrs.push_back(p);
                    }
                    for (void* p : ptrs) {
                        std::free(p);
                    }
                }
            });
        }
        while (ready.load(std::memory_order_acquire) < num_threads) {
            std::this_thread::yield();
        }
        start_ts = Clock::now();
        go.store(true, std::memory_order_release);
        for (auto& w : workers) {
            w.join();
        }
        const double sec = std::chrono::duration<double>(Clock::now() - start_ts).count();
        const double total_ops = static_cast<double>(num_threads * work);
        return sec > 0.0 ? (total_ops / sec) / 1e6 : 0.0;
    };

    std::vector<ScalingPoint> pts;
    double base_arx = 0.0;
    double base_mlc = 0.0;
    for (std::size_t t : counts) {
        // Warmup + best of 2 timed passes for stable multi-core scaling reading
        (void)measure_threads(t, true);
        const double arx_m = std::max(measure_threads(t, true), measure_threads(t, true));
        (void)measure_threads(t, false);
        const double mlc_m = std::max(measure_threads(t, false), measure_threads(t, false));
        if (t == 1) {
            base_arx = arx_m;
            base_mlc = mlc_m;
        }
        ScalingPoint pt;
        pt.threads = t;
        pt.arenix_m_ops = arx_m;
        pt.arenix_ns = arx_m > 0.0 ? (1000.0 * static_cast<double>(t) / arx_m) : 0.0;
        pt.arenix_efficiency_pct =
            base_arx > 0.0 ? (arx_m / (static_cast<double>(t) * base_arx)) * 100.0 : 0.0;
        pt.malloc_m_ops = mlc_m;
        pt.malloc_ns = mlc_m > 0.0 ? (1000.0 * static_cast<double>(t) / mlc_m) : 0.0;
        pt.malloc_efficiency_pct =
            base_mlc > 0.0 ? (mlc_m / (static_cast<double>(t) * base_mlc)) * 100.0 : 0.0;
        pts.push_back(pt);
    }
    return pts;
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

std::string format_bytes(std::size_t bytes) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1);
    if (bytes >= 1024ULL * 1024ULL) {
        oss << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << " MiB";
    } else if (bytes >= 1024ULL) {
        oss << (static_cast<double>(bytes) / 1024.0) << " KiB";
    } else {
        oss << bytes << " B";
    }
    return oss.str();
}

WorkloadResult run_workload(const WorkloadSpec& spec,
                            std::size_t iterations,
                            std::size_t reps,
                            std::size_t initial_cap,
                            arenix::GrowthPolicy policy) {
    std::vector<double> arenix_samples;
    std::vector<double> reset_samples;
    std::vector<double> malloc_samples;
    std::vector<double> pmr_samples;
    std::vector<double> mimalloc_samples;
    std::vector<double> jemalloc_samples;
    arenix_samples.reserve(reps);
    reset_samples.reserve(reps);
    malloc_samples.reserve(reps);
    pmr_samples.reserve(reps);
    arenix::PerfCounterGroup perf_group;
    arenix::PerfMetrics last_perf{};

    arenix::Stats last_stats{};
    constexpr std::size_t kMixedSizes[] = {16, 32, 48, 64, 128, 24};
    constexpr std::size_t kMixedAligns[] = {8, 16, 8, 64, 32, 8};
    constexpr std::size_t kPatternCount = 6;

    const std::size_t eff_cap =
        (spec.id == "f") ? std::min<std::size_t>(initial_cap, 4096) : initial_cap;
    const arenix::GrowthPolicy eff_policy =
        (spec.id == "f" && policy == arenix::GrowthPolicy::None)
            ? arenix::GrowthPolicy::Geometric2x
            : policy;

    std::size_t ops_per_rep = iterations;

    // 1 warmup + `reps` measured runs
    for (std::size_t r = 0; r < reps + 1; ++r) {
        const bool record = (r > 0);
        double a_ns = 0.0;
        double rst_ns = 0.0;
        double m_ns = 0.0;
        double p_ns = 0.0;

        if (spec.id == "a" || spec.id == "c" || spec.id == "f") {
            const std::size_t cap = (spec.id == "f") ? eff_cap : std::max(eff_cap, iterations * 64);
            arenix::Region region(cap, eff_policy);
            if (record) perf_group.start();
            const auto t0 = Clock::now();
            for (std::size_t i = 0; i < iterations; ++i) {
                const std::size_t sz = (spec.id == "a") ? 32 : kMixedSizes[i % kPatternCount];
                const std::size_t al = (spec.id == "a") ? 16 : kMixedAligns[i % kPatternCount];
                void* p = region.allocate(sz, al);
                do_not_optimize(p);
            }
            const auto t1 = Clock::now();
            if (record) {
                perf_group.stop();
                last_perf = perf_group.read();
            }
            const arenix::Stats snap = region.stats();
            const auto r0 = Clock::now();
            region.reset();
            const auto r1 = Clock::now();

            a_ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / static_cast<double>(iterations);
            rst_ns = std::chrono::duration<double, std::nano>(r1 - r0).count();
            if (record) last_stats = snap;

#ifdef ARENIX_HAS_MIMALLOC
            {
                std::vector<void*> mi_ptrs;
                mi_ptrs.reserve(iterations);
                const auto mi0 = Clock::now();
                for (std::size_t i = 0; i < iterations; ++i) {
                    const std::size_t sz = (spec.id == "a") ? 32 : kMixedSizes[i % kPatternCount];
                    void* p = mi_malloc(sz);
                    do_not_optimize(p);
                    mi_ptrs.push_back(p);
                }
                for (void* p : mi_ptrs) mi_free(p);
                const auto mi1 = Clock::now();
                if (record) {
                    mimalloc_samples.push_back(
                        std::chrono::duration<double, std::nano>(mi1 - mi0).count() /
                        static_cast<double>(iterations));
                }
            }
#endif
            std::vector<void*> ptrs;
            ptrs.reserve(iterations);
            const auto m0 = Clock::now();
            for (std::size_t i = 0; i < iterations; ++i) {
                const std::size_t sz = (spec.id == "a") ? 32 : kMixedSizes[i % kPatternCount];
                void* p = std::malloc(sz);
                do_not_optimize(p);
                ptrs.push_back(p);
            }
            for (void* p : ptrs) {
                std::free(p);
            }
            const auto m1 = Clock::now();
            m_ns = std::chrono::duration<double, std::nano>(m1 - m0).count() / static_cast<double>(iterations);

            std::pmr::monotonic_buffer_resource pmr_res(cap);
            const auto p0 = Clock::now();
            for (std::size_t i = 0; i < iterations; ++i) {
                const std::size_t sz = (spec.id == "a") ? 32 : kMixedSizes[i % kPatternCount];
                const std::size_t al = (spec.id == "a") ? 16 : kMixedAligns[i % kPatternCount];
                void* p = pmr_res.allocate(sz, al);
                do_not_optimize(p);
            }
            pmr_res.release();
            const auto p1 = Clock::now();
            p_ns = std::chrono::duration<double, std::nano>(p1 - p0).count() / static_cast<double>(iterations);
        } else if (spec.id == "b" || spec.id == "d") {
            const std::size_t rounds = 10;
            const std::size_t per_round = std::max<std::size_t>(1, iterations / rounds);
            ops_per_rep = rounds * per_round;
            const std::size_t cap = std::max(eff_cap, per_round * 64);

            arenix::Region region(cap, eff_policy);
            double total_reset_ns = 0.0;
            double total_alloc_ns = 0.0;
            arenix::Stats peak_snap{};

            for (std::size_t rnd = 0; rnd < rounds; ++rnd) {
                const auto t0 = Clock::now();
                for (std::size_t i = 0; i < per_round; ++i) {
                    void* p = region.allocate(32, 16);
                    do_not_optimize(p);
                }
                const auto t1 = Clock::now();
                if (rnd == rounds - 1) peak_snap = region.stats();
                const auto r0 = Clock::now();
                region.reset();
                const auto r1 = Clock::now();
                total_alloc_ns += std::chrono::duration<double, std::nano>(t1 - t0).count();
                total_reset_ns += std::chrono::duration<double, std::nano>(r1 - r0).count();
            }
            a_ns = total_alloc_ns / static_cast<double>(ops_per_rep);
            rst_ns = total_reset_ns / static_cast<double>(rounds);
            if (record) last_stats = peak_snap;

            std::vector<void*> ptrs;
            ptrs.reserve(per_round);
            const auto m0 = Clock::now();
            for (std::size_t rnd = 0; rnd < rounds; ++rnd) {
                ptrs.clear();
                for (std::size_t i = 0; i < per_round; ++i) {
                    void* p = std::malloc(32);
                    do_not_optimize(p);
                    ptrs.push_back(p);
                }
                for (void* p : ptrs) {
                    std::free(p);
                }
            }
            const auto m1 = Clock::now();
            m_ns = std::chrono::duration<double, std::nano>(m1 - m0).count() / static_cast<double>(ops_per_rep);

            const auto p0 = Clock::now();
            for (std::size_t rnd = 0; rnd < rounds; ++rnd) {
                std::pmr::monotonic_buffer_resource pmr_res(cap);
                for (std::size_t i = 0; i < per_round; ++i) {
                    void* p = pmr_res.allocate(32, 16);
                    do_not_optimize(p);
                }
                pmr_res.release();
            }
            const auto p1 = Clock::now();
            p_ns = std::chrono::duration<double, std::nano>(p1 - p0).count() / static_cast<double>(ops_per_rep);
        } else {
            // Workload E: Checkpoint & Rollback (scratchpad backtracking pattern)
            const std::size_t steps = std::max<std::size_t>(1, iterations / 4);
            ops_per_rep = steps * 4;
            const std::size_t cap = std::max(eff_cap, steps * 64);

            arenix::Region region(cap, eff_policy);
            const auto t0 = Clock::now();
            for (std::size_t i = 0; i < steps; ++i) {
                void* keep = region.allocate(32, 16);
                do_not_optimize(keep);
                auto cp = region.checkpoint();
                for (int k = 0; k < 3; ++k) {
                    void* scratch = region.allocate(64, 16);
                    do_not_optimize(scratch);
                }
                const bool ok = region.rollback(cp);
                do_not_optimize(ok);
            }
            const auto t1 = Clock::now();
            const arenix::Stats snap = region.stats();
            const auto r0 = Clock::now();
            region.reset();
            const auto r1 = Clock::now();
            a_ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / static_cast<double>(ops_per_rep);
            rst_ns = std::chrono::duration<double, std::nano>(r1 - r0).count();
            if (record) last_stats = snap;

            // Equivalent baseline with malloc/free (free scratch each step, free keep at end)
            std::vector<void*> kept;
            kept.reserve(steps);
            const auto m0 = Clock::now();
            for (std::size_t i = 0; i < steps; ++i) {
                kept.push_back(std::malloc(32));
                void* s0 = std::malloc(64);
                void* s1 = std::malloc(64);
                void* s2 = std::malloc(64);
                do_not_optimize(s0);
                do_not_optimize(s1);
                do_not_optimize(s2);
                std::free(s2);
                std::free(s1);
                std::free(s0);
            }
            for (void* p : kept) {
                std::free(p);
            }
            const auto m1 = Clock::now();
            m_ns = std::chrono::duration<double, std::nano>(m1 - m0).count() / static_cast<double>(ops_per_rep);

            // Equivalent PMR baseline (nested monotonic buffer isn't directly rollback-capable,
            // so release scratch buffer per step to model equivalent semantics honestly).
            std::pmr::monotonic_buffer_resource keep_res(cap);
            std::byte stack_buf[512];
            const auto p0 = Clock::now();
            for (std::size_t i = 0; i < steps; ++i) {
                void* keep = keep_res.allocate(32, 16);
                do_not_optimize(keep);
                std::pmr::monotonic_buffer_resource scratch_res(stack_buf, sizeof(stack_buf));
                for (int k = 0; k < 3; ++k) {
                    void* s = scratch_res.allocate(64, 16);
                    do_not_optimize(s);
                }
                scratch_res.release();
            }
            keep_res.release();
            const auto p1 = Clock::now();
            p_ns = std::chrono::duration<double, std::nano>(p1 - p0).count() / static_cast<double>(ops_per_rep);
        }

        if (record) {
            arenix_samples.push_back(a_ns);
            reset_samples.push_back(rst_ns);
            malloc_samples.push_back(m_ns);
            pmr_samples.push_back(p_ns);
        }
    }

    WorkloadResult res;
    res.spec = spec;
    res.iterations = ops_per_rep;
    res.reps = reps;
    res.initial_capacity = eff_cap;
    res.policy = arenix::to_string(eff_policy);
    res.arenix_ns = summarize(arenix_samples);
    res.malloc_ns = summarize(malloc_samples);
    res.pmr_ns = summarize(pmr_samples);
    if (!mimalloc_samples.empty()) res.mimalloc_median_ns = summarize(mimalloc_samples).median;
    if (!jemalloc_samples.empty()) res.jemalloc_median_ns = summarize(jemalloc_samples).median;
    res.perf = last_perf;
    res.arenix_reset_ns_median = summarize(reset_samples).median;
    res.throughput_m = res.arenix_ns.median > 0.0 ? (1000.0 / res.arenix_ns.median) : 0.0;
    res.stats = last_stats;
    res.utilization_pct = last_stats.total_capacity > 0
                              ? (100.0 * static_cast<double>(last_stats.used_bytes) /
                                 static_cast<double>(last_stats.total_capacity))
                              : 0.0;
    res.padding_pct = last_stats.used_bytes > 0
                          ? (100.0 * static_cast<double>(last_stats.alignment_padding) /
                             static_cast<double>(last_stats.used_bytes))
                          : 0.0;

    if (res.arenix_ns.median <= res.pmr_ns.median && res.arenix_ns.median <= res.malloc_ns.median) {
        res.winner = "arenix";
    } else if (res.pmr_ns.median <= res.malloc_ns.median) {
        res.winner = "std::pmr";
    } else {
        res.winner = "malloc";
    }
    return res;
}

std::string build_json(const std::vector<WorkloadResult>& results,
                       const std::vector<ScalingPoint>& scaling,
                       const std::string& perf_status) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "{\n"
        << "  \"schema_version\": 2,\n"
        << "  \"metadata\": {\n"
        << "    \"cpu\": \"" << json_escape(detect_cpu_model()) << "\",\n"
        << "    \"cores\": " << std::thread::hardware_concurrency() << ",\n"
        << "    \"os\": \"" << json_escape(detect_os()) << "\",\n"
        << "    \"compiler\": \"" << json_escape(detect_compiler()) << "\",\n"
        << "    \"build_type\": \""
#ifdef NDEBUG
        << "Release"
#else
        << "Debug"
#endif
        << "\",\n"
        << "    \"minimal_stats\": "
#ifdef ARENIX_MINIMAL_STATS
        << "true"
#else
        << "false"
#endif
        << ",\n"
        << "    \"hugepages\": "
#ifdef ARENIX_ENABLE_HUGEPAGES
        << "true"
#else
        << "false"
#endif
        << ",\n"
        << "    \"debug_poison\": "
#ifdef ARENIX_DEBUG_POISON
        << "true"
#else
        << "false"
#endif
        << ",\n"
        << "    \"mimalloc_available\": "
#ifdef ARENIX_HAS_MIMALLOC
        << "true"
#else
        << "false"
#endif
        << ",\n"
        << "    \"jemalloc_available\": "
#ifdef ARENIX_HAS_JEMALLOC
        << "true"
#else
        << "false"
#endif
        << ",\n"
        << "    \"perf_status\": \"" << json_escape(perf_status) << "\"\n"
        << "  },\n"
        << "  \"workloads\": [\n";

    for (std::size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        const double vs_malloc = r.arenix_ns.median > 0.0 ? r.malloc_ns.median / r.arenix_ns.median : 0.0;
        const double vs_pmr = r.arenix_ns.median > 0.0 ? r.pmr_ns.median / r.arenix_ns.median : 0.0;
        oss << "    {\n"
            << "      \"id\": \"" << r.spec.id << "\",\n"
            << "      \"name\": \"" << json_escape(r.spec.name) << "\",\n"
            << "      \"description\": \"" << json_escape(r.spec.description) << "\",\n"
            << "      \"iterations\": " << r.iterations << ",\n"
            << "      \"reps\": " << r.reps << ",\n"
            << "      \"policy\": \"" << r.policy << "\",\n"
            << "      \"initial_capacity\": " << r.initial_capacity << ",\n"
            << "      \"arenix_median_ns\": " << r.arenix_ns.median << ",\n"
            << "      \"arenix_p50_ns\": " << r.arenix_ns.median << ",\n"
            << "      \"arenix_p95_ns\": " << r.arenix_ns.p95 << ",\n"
            << "      \"arenix_p99_ns\": " << r.arenix_ns.p99 << ",\n"
            << "      \"arenix_min_ns\": " << r.arenix_ns.min << ",\n"
            << "      \"arenix_max_ns\": " << r.arenix_ns.max << ",\n"
            << "      \"arenix_stddev_ns\": " << r.arenix_ns.stddev << ",\n"
            << "      \"arenix_reset_ns\": " << r.arenix_reset_ns_median << ",\n"
            << "      \"malloc_median_ns\": " << r.malloc_ns.median << ",\n"
            << "      \"pmr_median_ns\": " << r.pmr_ns.median << ",\n"
            << "      \"mimalloc_median_ns\": " << r.mimalloc_median_ns << ",\n"
            << "      \"jemalloc_median_ns\": " << r.jemalloc_median_ns << ",\n"
            << "      \"speedup_vs_malloc\": " << vs_malloc << ",\n"
            << "      \"speedup_vs_pmr\": " << vs_pmr << ",\n"
            << "      \"throughput_m\": " << r.throughput_m << ",\n"
            << "      \"utilization_pct\": " << r.utilization_pct << ",\n"
            << "      \"padding_pct\": " << r.padding_pct << ",\n"
            << "      \"active_blocks\": " << r.stats.active_blocks << ",\n"
            << "      \"growth_events\": " << r.stats.growth_events << ",\n"
            << "      \"peak_bytes\": " << r.stats.peak_bytes << ",\n"
            << "      \"total_capacity\": " << r.stats.total_capacity << ",\n"
            << "      \"perf_cycles\": " << r.perf.cycles << ",\n"
            << "      \"perf_instructions\": " << r.perf.instructions << ",\n"
            << "      \"perf_ipc\": " << r.perf.ipc() << ",\n"
            << "      \"perf_l1d_misses\": " << r.perf.l1d_misses << ",\n"
            << "      \"perf_llc_misses\": " << r.perf.llc_misses << ",\n"
            << "      \"perf_branch_misses\": " << r.perf.branch_misses << ",\n"
            << "      \"perf_dtlb_load_misses\": " << r.perf.dtlb_load_misses << ",\n"
            << "      \"winner\": \"" << r.winner << "\"\n"
            << "    }" << (i + 1 < results.size() ? "," : "") << "\n";
    }
    oss << "  ],\n  \"scaling\": [\n";
    for (std::size_t i = 0; i < scaling.size(); ++i) {
        const auto& s = scaling[i];
        oss << "    {\"threads\": " << s.threads
            << ", \"arenix_m_ops\": " << s.arenix_m_ops
            << ", \"arenix_ns\": " << s.arenix_ns
            << ", \"arenix_efficiency_pct\": " << s.arenix_efficiency_pct
            << ", \"malloc_m_ops\": " << s.malloc_m_ops
            << ", \"malloc_ns\": " << s.malloc_ns
            << ", \"malloc_efficiency_pct\": " << s.malloc_efficiency_pct
            << "}" << (i + 1 < scaling.size() ? "," : "") << "\n";
    }
    oss << "  ]\n}\n";
    return oss.str();
}

void print_table(const std::vector<WorkloadResult>& results,
                 const std::vector<ScalingPoint>& scaling,
                 const std::string& perf_status,
                 bool explain) {
    if (!results.empty()) {
        std::cout << "+--------------------------------------------------------------------------------------+\n";
        std::cout << "| ARENIX BENCHMARK SUITE v2.0 (Workloads A-F)  |  Median of repeated runs              |\n";
        std::cout << "|--------------------------------------------------------------------------------------|\n";
        std::cout << "| ID | Workload               | Arenix(ns) | malloc(ns) | std::pmr(ns) | Reset(ns) | Win |\n";
        std::cout << "|----+------------------------+------------+------------+--------------+-----------+-----|\n";

        std::cout << std::fixed;
        for (const auto& r : results) {
            std::cout << "| " << r.spec.id << "  | "
                      << std::left << std::setw(22) << r.spec.name << " | "
                      << std::right << std::setw(10) << std::setprecision(2) << r.arenix_ns.median << " | "
                      << std::setw(10) << std::setprecision(2) << r.malloc_ns.median << " | "
                      << std::setw(12) << std::setprecision(2) << r.pmr_ns.median << " | "
                      << std::setw(9) << std::setprecision(1) << r.arenix_reset_ns_median << " | "
                      << std::left << std::setw(3) << (r.winner == "arenix" ? "ARX" : (r.winner == "std::pmr" ? "PMR" : "MLC"))
                      << " |\n";
        }
        std::cout << "+--------------------------------------------------------------------------------------+\n";
    }
    if (!scaling.empty()) {
        std::cout << "+--------------------------------------------------------------------------------------+\n";
        std::cout << "| WORKLOAD G — MULTI-THREADED SCALING (ThreadLocalRegion vs malloc+free)               |\n";
        std::cout << "|--------------------------------------------------------------------------------------|\n";
        std::cout << "| Threads | Arenix M/s | Arenix Eff | malloc M/s | malloc Eff | Speedup vs malloc      |\n";
        std::cout << "|---------+------------+------------+------------+------------+------------------------|\n";
        std::cout << std::fixed;
        for (const auto& s : scaling) {
            const double spd = s.malloc_m_ops > 0.0 ? s.arenix_m_ops / s.malloc_m_ops : 0.0;
            std::cout << "| " << std::right << std::setw(7) << s.threads << " | "
                      << std::setw(10) << std::setprecision(1) << s.arenix_m_ops << " | "
                      << std::setw(9) << std::setprecision(1) << s.arenix_efficiency_pct << "% | "
                      << std::setw(10) << std::setprecision(1) << s.malloc_m_ops << " | "
                      << std::setw(9) << std::setprecision(1) << s.malloc_efficiency_pct << "% | "
                      << std::setw(21) << std::setprecision(1) << spd << "x |\n";
        }
        std::cout << "+--------------------------------------------------------------------------------------+\n";
    }
    std::cout << "Hardware/Perf: " << detect_cpu_model() << " | " << detect_os()
              << " | perf: " << perf_status << "\n";
    const bool has_je = std::any_of(results.begin(), results.end(),
                                    [](const WorkloadResult& r) { return r.jemalloc_median_ns > 0.0; });
    const bool has_mi = std::any_of(results.begin(), results.end(),
                                    [](const WorkloadResult& r) { return r.mimalloc_median_ns > 0.0; });
    const bool has_perf = std::any_of(results.begin(), results.end(),
                                      [](const WorkloadResult& r) { return r.perf.available; });
    if (has_je || has_mi || has_perf) {
        std::cout << "Extra Baselines / Hardware Counters:\n";
        std::cout << std::fixed;
        for (const auto& r : results) {
            std::cout << "  [" << r.spec.id << "]";
            if (has_je) {
                std::cout << " jemalloc=" << std::setprecision(2) << r.jemalloc_median_ns << " ns";
            }
            if (has_mi) {
                std::cout << " mimalloc=" << std::setprecision(2) << r.mimalloc_median_ns << " ns";
            }
            if (has_perf) {
                std::cout << " | IPC=" << std::setprecision(2) << r.perf.ipc()
                          << " cyc=" << r.perf.cycles
                          << " L1d_miss=" << r.perf.l1d_misses
                          << " LLC_miss=" << r.perf.llc_misses
                          << " br_miss=" << r.perf.branch_misses
                          << " dTLB_miss=" << r.perf.dtlb_load_misses;
            }
            std::cout << "\n";
        }
    }

    if (!explain) {
        return;
    }

    std::cout << "\nEXPLANATION\n";
    for (const auto& r : results) {
        const double vs_malloc = r.arenix_ns.median > 0.0 ? r.malloc_ns.median / r.arenix_ns.median : 0.0;
        const double vs_pmr = r.arenix_ns.median > 0.0 ? r.pmr_ns.median / r.arenix_ns.median : 0.0;
        std::cout << "  [" << r.spec.id << "] " << r.spec.name << ": "
                  << std::setprecision(1) << vs_malloc << "x vs malloc, "
                  << vs_pmr << "x vs std::pmr, p95=" << std::setprecision(2) << r.arenix_ns.p95
                  << " ns, util=" << std::setprecision(1) << r.utilization_pct << "%, "
                  << "pad=" << r.padding_pct << "%, growth=" << r.stats.growth_events
                  << " (peak " << format_bytes(r.stats.peak_bytes) << "). Winner: " << r.winner << ".\n";
    }
    std::cout << "  Note: Results depend on CPU, compiler flags, and workload lifetime patterns.\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string workload = "all";
    std::string policy_str = "geometric2x";
    std::string output_path;
    std::size_t iters = 50000;
    std::size_t reps = 5;
    std::size_t capacity = 65536;
    bool json = false;
    bool explain = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--workload") == 0 && i + 1 < argc) {
            workload = argv[++i];
        } else if (std::strcmp(argv[i], "--policy") == 0 && i + 1 < argc) {
            policy_str = argv[++i];
        } else if (std::strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            if (!parse_size_arg(argv[++i], 100, 2000000, &iters)) {
                std::cerr << "Invalid --iters value (expected integer in 100..2000000): " << argv[i] << "\n";
                return 2;
            }
        } else if (std::strcmp(argv[i], "--reps") == 0 && i + 1 < argc) {
            if (!parse_size_arg(argv[++i], 1, 25, &reps)) {
                std::cerr << "Invalid --reps value (expected integer in 1..25): " << argv[i] << "\n";
                return 2;
            }
        } else if (std::strcmp(argv[i], "--capacity") == 0 && i + 1 < argc) {
            if (!parse_size_arg(argv[++i], 256, 268435456, &capacity)) {
                std::cerr << "Invalid --capacity value (expected integer in 256..268435456): " << argv[i] << "\n";
                return 2;
            }
        } else if (std::strcmp(argv[i], "--output") == 0 && i + 1 < argc) {
            output_path = argv[++i];
        } else if (std::strcmp(argv[i], "--json") == 0) {
            json = true;
        } else if (std::strcmp(argv[i], "--explain") == 0) {
            explain = true;
        } else if (std::strcmp(argv[i], "--table") == 0) {
            json = false;
        } else if (std::strcmp(argv[i], "--help") == 0) {
            std::cout << "Usage: arenix-bench [--workload all|a|b|c|d|e|f|g] [--policy none|fixed|geometric2x]\n"
                      << "                    [--iters N] [--reps R] [--capacity B] [--table|--json]\n"
                      << "                    [--explain] [--output PATH]\n";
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
    const std::string perf_status = detect_perf_status();

    std::vector<WorkloadResult> results;
    for (const auto& spec : all_workloads()) {
        if (workload == "all" || workload == spec.id) {
            results.push_back(run_workload(spec, iters, reps, capacity, policy));
        }
    }
    std::vector<ScalingPoint> scaling;
    if (workload == "all" || workload == "g") {
        scaling = run_workload_g(iters, capacity);
    }
    if (results.empty() && scaling.empty()) {
        std::cerr << "Invalid workload: " << workload << " (expected all|a|b|c|d|e|f|g)\n";
        return 2;
    }

    const std::string json_text = build_json(results, scaling, perf_status);
    if (!output_path.empty()) {
        if (output_path.find("..") != std::string::npos) {
            std::cerr << "Refusing output path containing '..': " << output_path << "\n";
            return 2;
        }
        std::ofstream out(output_path, std::ios::trunc);
        if (!out.is_open()) {
            std::cerr << "Failed to open output file: " << output_path << "\n";
            return 1;
        }
        out << json_text;
    }

    if (json) {
        std::cout << json_text;
    } else {
        print_table(results, scaling, perf_status, explain);
    }
    return 0;
}
