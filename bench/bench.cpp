// Throughput and per-order latency benchmark. Compares the current engine against the frozen
// Stage 1 baseline on identical pre-generated order flow, interleaving the two on every repetition.
//
//   ./build/lob_bench [--ops N] [--warmup W] [--reps R] [--seed S] [--engine both|baseline|current] [--latency 0|1]
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

#include "baseline/order_book.h"
#include "lob/order_book.h"
#include "realistic_flow.h"

using namespace lob;
using Clock = std::chrono::steady_clock;
using lob::test::Op;

namespace {

volatile std::uint64_t g_sink;  // keeps the optimizer from discarding results

std::string cpu_name() {
#ifdef __APPLE__
    char buf[256];
    std::size_t len = sizeof(buf);
    if (sysctlbyname("machdep.cpu.brand_string", buf, &len, nullptr, 0) == 0) return buf;
#else
    std::ifstream f("/proc/cpuinfo");
    for (std::string line; std::getline(f, line);)
        if (line.rfind("model name", 0) == 0) return line.substr(line.find(':') + 2);
#endif
    return "unknown";
}

struct Series {
    std::vector<double> mops;         // one throughput sample per repetition (million orders/s)
    std::vector<std::uint32_t> lat;   // per-order latency in ns, all repetitions pooled
};

// Replay [0, warmup) untimed to reach a steady book, then measure [warmup, n).
template <class Book>
void one_rep(const std::vector<Op>& ops, std::size_t warmup, Series& s, bool latency) {
    std::vector<Event> out;
    out.reserve(256);
    std::uint64_t sink = 0;

    {  // throughput pass: one clock read around the whole measured region
        Book book;
        for (std::size_t i = 0; i < warmup; ++i) { out.clear(); lob::test::apply(book, ops[i], out); }
        const auto t0 = Clock::now();
        for (std::size_t i = warmup; i < ops.size(); ++i) {
            out.clear();
            lob::test::apply(book, ops[i], out);
            sink += out.size();
        }
        const auto t1 = Clock::now();
        const double secs = std::chrono::duration<double>(t1 - t0).count();
        s.mops.push_back(static_cast<double>(ops.size() - warmup) / secs / 1e6);
        sink += book.order_count();
    }
    if (latency) {  // latency pass: a clock read around every order
        Book book;
        for (std::size_t i = 0; i < warmup; ++i) { out.clear(); lob::test::apply(book, ops[i], out); }
        for (std::size_t i = warmup; i < ops.size(); ++i) {
            out.clear();
            const auto t0 = Clock::now();
            lob::test::apply(book, ops[i], out);
            const auto t1 = Clock::now();
            s.lat.push_back(static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()));
            sink += out.size();
        }
    }
    g_sink += sink;
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

std::uint32_t pct(std::vector<std::uint32_t>& v, double p) {  // v must be sorted
    return v[std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<double>(v.size())))];
}

void report(const char* name, Series& s) {
    const auto [lo, hi] = std::minmax_element(s.mops.begin(), s.mops.end());
    std::printf("%-9s %8.2f M ord/s (min %.2f, max %.2f)", name, median(s.mops), *lo, *hi);
    if (!s.lat.empty()) {
        std::sort(s.lat.begin(), s.lat.end());
        std::printf(" | latency ns: p50 %u  p90 %u  p99 %u  p99.9 %u  max %u", pct(s.lat, 0.50), pct(s.lat, 0.90),
                    pct(s.lat, 0.99), pct(s.lat, 0.999), s.lat.back());
    }
    std::printf("\n");
}

// Timer cost and granularity, so latency numbers can be read honestly.
void timer_report() {
    std::vector<std::uint32_t> d;
    for (int i = 0; i < 200000; ++i) {
        const auto a = Clock::now();
        const auto b = Clock::now();
        d.push_back(static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count()));
    }
    std::sort(d.begin(), d.end());
    std::printf("timer: back-to-back now() median %u ns, p99 %u ns (latency numbers include this)\n", d[d.size() / 2],
                d[d.size() * 99 / 100]);
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t n = 2000000, warmup = 200000;
    int reps = 7;
    std::uint64_t seed = 42;
    std::string engine = "both";
    bool latency = true;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--ops")) n = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--warmup")) warmup = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--reps")) reps = std::atoi(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--seed")) seed = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--engine")) engine = argv[i + 1];
        else if (!std::strcmp(argv[i], "--latency")) latency = std::atoi(argv[i + 1]) != 0;
        else { std::fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    if (warmup >= n) { std::fprintf(stderr, "--warmup must be smaller than --ops\n"); return 2; }

    std::printf("cpu:      %s\ncompiler: %s\nbuild:    %s %s\n", cpu_name().c_str(), __VERSION__, LOB_BUILD_TYPE, LOB_CXX_FLAGS);
    std::printf("run:      %zu orders (%zu warm-up, %zu measured), %d reps, seed %llu\n", n, warmup, n - warmup, reps,
                static_cast<unsigned long long>(seed));

    lob::bench::FlowStats st;
    const std::vector<Op> ops = lob::bench::RealisticFlow(seed).generate(n, st);
    std::printf("flow:     %.1f%% cancels, %.1f%% modifies, %.1f%% submits, %zu trades (%.2f per order), "
                "cancel hit rate %.1f%%, %zu orders resting at end\n",
                100.0 * st.cancels / st.ops, 100.0 * st.modifies / st.ops, 100.0 * st.submits / st.ops, st.trades,
                static_cast<double>(st.trades) / st.ops, 100.0 * st.cancel_hits / st.cancels, st.resting_at_end);

    {  // Both engines must produce byte-identical event streams, or the comparison is meaningless.
        baseline::OrderBook a;
        OrderBook b;
        std::vector<Event> ea, eb;
        for (std::size_t i = 0; i < ops.size(); ++i) {
            ea.clear();
            eb.clear();
            lob::test::apply(a, ops[i], ea);
            lob::test::apply(b, ops[i], eb);
            if (ea != eb) { std::fprintf(stderr, "engines diverge at op %zu\n", i); return 1; }
        }
        std::printf("check:    baseline and current engines emit identical events for all %zu orders\n", ops.size());
    }
    timer_report();

    const bool run_base = engine != "current", run_cur = engine != "baseline";
    Series base, cur;
    if (run_base) one_rep<baseline::OrderBook>(ops, warmup, base, latency);  // discarded: process warm-up
    if (run_cur) one_rep<OrderBook>(ops, warmup, cur, latency);
    base = Series{};
    cur = Series{};
    for (int r = 0; r < reps; ++r) {  // interleaved so drift and thermal state hit both equally
        if (run_base) one_rep<baseline::OrderBook>(ops, warmup, base, latency);
        if (run_cur) one_rep<OrderBook>(ops, warmup, cur, latency);
    }
    std::printf("\n");
    if (run_base) report("baseline", base);
    if (run_cur) report("current", cur);
    if (run_base && run_cur) std::printf("speedup:  %.2fx throughput (median)\n", median(cur.mops) / median(base.mops));
    return 0;
}
