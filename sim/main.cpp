// Runs the CST-style simulation and writes CSVs for sim/plot.py.
//
//   ./build/sim/lob_sim [--duration T] [--warmup W] [--window dt] [--seed S] [--out DIR]
//                       [--k K] [--alpha A] [--theta TH] [--mu MU] [--depth D]
//
// Outputs in DIR: timeseries.csv, depth_profile.csv, impact_by_size.csv. Times are in model time units.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "cst_model.h"

using namespace lob;
using lob::sim::CstParams;
using lob::sim::CstSimulator;
using lob::sim::Step;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr int kProfileTicks = 30;

struct Window {
    std::size_t messages = 0, trades = 0, market_orders = 0, filled = 0, cancelled = 0;
    Qty traded = 0, limit_qty = 0;
    double impact_sum = 0;
};

struct Moments {
    std::size_t n = 0;
    double sum = 0, sumsq = 0;
    void add(double x) { ++n; sum += x; sumsq += x * x; }
    double mean() const { return n ? sum / static_cast<double>(n) : kNaN; }
    double stderr_() const {
        if (n < 2) return kNaN;
        const double m = mean(), var = (sumsq - static_cast<double>(n) * m * m) / static_cast<double>(n - 1);
        return std::sqrt(std::max(0.0, var) / static_cast<double>(n));
    }
};

Qty depth_near(const OrderBook& b, Side side, Price from, int ticks) {
    Qty sum = 0;
    for (int i = 0; i < ticks; ++i) sum += b.depth_at(side, side == Side::Buy ? from - i : from + i);
    return sum;
}

}  // namespace

int main(int argc, char** argv) {
    CstParams p;
    double duration = 20000, warmup = 2000, window = 20;
    std::uint64_t seed = 1;
    std::string out_dir = "sim/output";
    for (int i = 1; i + 1 < argc; i += 2) {
        const char* a = argv[i];
        const char* v = argv[i + 1];
        if (!std::strcmp(a, "--duration")) duration = std::atof(v);
        else if (!std::strcmp(a, "--warmup")) warmup = std::atof(v);
        else if (!std::strcmp(a, "--window")) window = std::atof(v);
        else if (!std::strcmp(a, "--seed")) seed = std::strtoull(v, nullptr, 10);
        else if (!std::strcmp(a, "--out")) out_dir = v;
        else if (!std::strcmp(a, "--k")) p.k = std::atof(v);
        else if (!std::strcmp(a, "--alpha")) p.alpha = std::atof(v);
        else if (!std::strcmp(a, "--theta")) p.theta = std::atof(v);
        else if (!std::strcmp(a, "--mu")) p.mu = std::atof(v);
        else if (!std::strcmp(a, "--depth")) p.depth = std::atoi(v);
        else { std::fprintf(stderr, "unknown option %s\n", a); return 2; }
    }
    std::filesystem::create_directories(out_dir);
    std::FILE* ts = std::fopen((out_dir + "/timeseries.csv").c_str(), "w");
    if (!ts) { std::fprintf(stderr, "cannot write to %s\n", out_dir.c_str()); return 1; }
    std::fprintf(ts, "time,mid,best_bid,best_ask,spread,bid_depth5,ask_depth5,bid_total,ask_total,resting_orders,"
                     "messages,trades,traded_qty,limit_qty,limit_fill_rate,order_to_trade,market_orders,mean_impact\n");

    CstSimulator sim(p, seed);
    std::vector<Event> out;
    const auto wall0 = std::chrono::steady_clock::now();

    // Burn-in: let the seeded book relax to its stationary shape (relaxation time ~ 1/theta).
    while (sim.time() < warmup) { out.clear(); sim.step(out); }

    // Everything below is measured.
    const double t0 = sim.time();
    double next_edge = t0 + window;
    Window w;
    Window total;
    std::size_t steps = 0;
    Moments spread_m, depth5_m;
    std::map<Qty, Moments> impact_by_size;
    Moments impact_all;
    std::vector<double> depth_bid(kProfileTicks + 1, 0), depth_ask(kProfileTicks + 1, 0);
    std::size_t snapshots = 0;

    auto flush = [&](double edge) {
        const OrderBook& b = sim.book();
        const auto bb = b.best_bid(), ba = b.best_ask();
        const double mid = sim.mid();
        const double spread = bb && ba ? static_cast<double>(*ba - *bb) : kNaN;
        const double bd5 = bb ? static_cast<double>(depth_near(b, Side::Buy, *bb, 5)) : kNaN;
        const double ad5 = ba ? static_cast<double>(depth_near(b, Side::Sell, *ba, 5)) : kNaN;
        const std::size_t terminated = w.filled + w.cancelled;
        std::fprintf(ts, "%.3f,%.1f,%lld,%lld,%.1f,%.0f,%.0f,%lld,%lld,%zu,%zu,%zu,%lld,%lld,%.4f,%.3f,%zu,%.4f\n", edge, mid,
                     bb ? static_cast<long long>(*bb) : -1, ba ? static_cast<long long>(*ba) : -1, spread, bd5, ad5,
                     static_cast<long long>(b.volume(Side::Buy)), static_cast<long long>(b.volume(Side::Sell)),
                     b.order_count(), w.messages, w.trades, static_cast<long long>(w.traded),
                     static_cast<long long>(w.limit_qty),
                     terminated ? static_cast<double>(w.filled) / static_cast<double>(terminated) : kNaN,
                     w.trades ? static_cast<double>(w.messages) / static_cast<double>(w.trades) : kNaN, w.market_orders,
                     w.market_orders ? w.impact_sum / static_cast<double>(w.market_orders) : kNaN);

        if (!std::isnan(spread)) spread_m.add(spread);
        if (!std::isnan(bd5) && !std::isnan(ad5)) depth5_m.add(0.5 * (bd5 + ad5));
        // Depth by distance from mid, so it can be compared with the model's arrival rate lambda(d).
        const Price ce = static_cast<Price>(std::ceil(mid)), fl = static_cast<Price>(std::floor(mid));
        for (int d = 1; d <= kProfileTicks; ++d) {
            depth_bid[static_cast<std::size_t>(d)] += static_cast<double>(b.depth_at(Side::Buy, ce - d));
            depth_ask[static_cast<std::size_t>(d)] += static_cast<double>(b.depth_at(Side::Sell, fl + d));
        }
        ++snapshots;
        w = Window{};
    };

    while (sim.time() < t0 + duration) {
        out.clear();
        const Step s = sim.step(out);
        while (s.time >= next_edge) {  // the event belongs to the window after this edge
            flush(next_edge);
            next_edge += window;
        }
        ++steps;
        ++w.messages;
        ++total.messages;
        w.trades += static_cast<std::size_t>(s.trades);
        total.trades += static_cast<std::size_t>(s.trades);
        w.traded += s.traded;
        total.traded += s.traded;
        w.filled += static_cast<std::size_t>(s.orders_filled);
        total.filled += static_cast<std::size_t>(s.orders_filled);
        switch (s.kind) {
            case Step::Kind::Limit:
                w.limit_qty += s.qty;
                total.limit_qty += s.qty;
                break;
            case Step::Kind::Cancel:
                ++w.cancelled;
                ++total.cancelled;
                break;
            case Step::Kind::Market: {
                ++w.market_orders;
                ++total.market_orders;
                // Immediate price impact: signed move of the mid caused by this order, in ticks.
                const double sign = s.side == Side::Buy ? 1.0 : -1.0;
                const double impact = sign * (s.mid_after - s.mid_before);
                w.impact_sum += impact;
                impact_all.add(impact);
                impact_by_size[std::min<Qty>(s.qty, 12)].add(impact);
                break;
            }
        }
    }
    std::fclose(ts);
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();

    std::FILE* dp = std::fopen((out_dir + "/depth_profile.csv").c_str(), "w");
    std::fprintf(dp, "distance,bid_qty,ask_qty,model_qty\n");
    for (int d = 1; d <= kProfileTicks; ++d) {
        // Rough steady-state prediction ignoring executions: arrivals / cancel rate, in lots.
        const double model = p.mean_limit_size * p.k * std::pow(d, -p.alpha) / p.theta;
        std::fprintf(dp, "%d,%.3f,%.3f,%.3f\n", d, depth_bid[static_cast<std::size_t>(d)] / static_cast<double>(snapshots),
                     depth_ask[static_cast<std::size_t>(d)] / static_cast<double>(snapshots), model);
    }
    std::fclose(dp);

    std::FILE* ip = std::fopen((out_dir + "/impact_by_size.csv").c_str(), "w");
    std::fprintf(ip, "size,orders,mean_impact_ticks,stderr\n");
    for (const auto& [size, m] : impact_by_size)
        std::fprintf(ip, "%lld%s,%zu,%.4f,%.4f\n", static_cast<long long>(size), size == 12 ? "+" : "", m.n, m.mean(), m.stderr_());
    std::fclose(ip);

    const std::size_t terminated = total.filled + total.cancelled;
    std::printf("model:      lambda(d)=%.3g/d^%.3g (d<=%d), mu=%.3g/side, theta=%.3g, sizes %.3g limit / %.3g market, seed %llu\n",
                p.k, p.alpha, p.depth, p.mu, p.theta, p.mean_limit_size, p.mean_market_size,
                static_cast<unsigned long long>(seed));
    std::printf("run:        %.0f time units measured after %.0f warm-up, %zu events, %.2fs wall (%.2f M events/s)\n", duration,
                warmup, steps, wall, static_cast<double>(steps) / wall / 1e6);
    std::printf("mix:        %.1f%% limit, %.1f%% market, %.1f%% cancel\n",
                100.0 * static_cast<double>(steps - total.market_orders - total.cancelled) / static_cast<double>(steps),
                100.0 * static_cast<double>(total.market_orders) / static_cast<double>(steps),
                100.0 * static_cast<double>(total.cancelled) / static_cast<double>(steps));
    std::printf("spread:     mean %.2f ticks\n", spread_m.mean());
    std::printf("depth:      mean %.1f lots within 5 ticks of the touch (per side)\n", depth5_m.mean());
    std::printf("fill rate:  %.1f%% of limit orders end by being filled, %.1f%% by cancellation\n",
                100.0 * static_cast<double>(total.filled) / static_cast<double>(terminated),
                100.0 * static_cast<double>(total.cancelled) / static_cast<double>(terminated));
    std::printf("order/trade: %.2f messages per trade (%zu trades, %lld lots)\n",
                static_cast<double>(total.messages) / static_cast<double>(total.trades), total.trades,
                static_cast<long long>(total.traded));
    std::printf("impact:     mean %.3f ticks per market order (n=%zu, se %.3f)\n", impact_all.mean(), impact_all.n,
                impact_all.stderr_());
    std::printf("wrote:      %s/{timeseries,depth_profile,impact_by_size}.csv\n", out_dir.c_str());
    return 0;
}
