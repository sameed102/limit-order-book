#pragma once

// Zero-intelligence order flow in the style of Cont, Stoikov and Talreja (2010), "A stochastic model
// for order book dynamics", driving the real matching engine. Continuous time, every event type is
// an independent Poisson process (simulated exactly with the Gillespie algorithm):
//
//   limit orders   buy at price p < mid (and below the best ask), sell at p > mid (above the best bid);
//                  arrival rate at a price d ticks from mid is  lambda(d) = k / d^alpha  per unit time,
//                  so liquidity is added mostly near the touch and thins out with distance.
//   market orders  buys at rate mu, sells at rate mu.
//   cancellations  each resting order is cancelled at rate theta (exponential lifetime).
//
// Sizes are 1 + Geometric, with the configured means. There is no strategy, no information and no
// memory: the only state is the book itself. The mid-price is not an input, it emerges from the book.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

#include "lob/order_book.h"

namespace lob::sim {

struct CstParams {
    double k = 0.5;      // limit arrival rate per price level at distance 1 tick from mid
    double alpha = 1.0;  // power-law decay of the arrival rate with distance from mid
    int depth = 50;      // limit orders arrive up to this many ticks from mid on each side
    double theta = 0.05; // cancellation rate per resting order
    double mu = 0.4;     // market order rate, per side
    double mean_limit_size = 2.0;
    double mean_market_size = 3.0;
    Price start_mid = 10000;
};

// What one simulated event did.
struct Step {
    enum class Kind { Limit, Market, Cancel } kind = Kind::Limit;
    double time = 0;
    Side side = Side::Buy;
    OrderId id = 0;
    Qty qty = 0;               // requested size; for a cancel, the quantity removed
    double mid_before = 0;
    double mid_after = 0;
    int trades = 0;            // trade events caused
    Qty traded = 0;            // quantity traded
    int orders_filled = 0;     // resting orders completely consumed
};

class CstSimulator {
public:
    CstSimulator(const CstParams& p, std::uint64_t seed) : p_(p), rng_(seed), last_mid_(static_cast<double>(p.start_mid)) {
        rate_.resize(static_cast<std::size_t>(p.depth) + 3);
        for (std::size_t d = 1; d < rate_.size(); ++d) rate_[d] = p.k * std::pow(static_cast<double>(d), -p.alpha);

        std::vector<Event> ignore;  // seed a modest, symmetric book so the first events have something to hit
        for (int d = 1; d <= 20; ++d) {
            seed_order(Side::Buy, p.start_mid - d, 4, ignore);
            seed_order(Side::Sell, p.start_mid + d, 4, ignore);
        }
    }

    // Advance to the next event, apply it to the engine, and append the engine's events to `out`.
    Step step(std::vector<Event>& out) {
        Step s;
        s.mid_before = mid();
        build_candidates();

        const double market_rate = 2 * p_.mu;
        const double cancel_rate = p_.theta * static_cast<double>(live_.size());
        const double total = limit_rate_ + market_rate + cancel_rate;
        t_ += -std::log1p(-uniform()) / total;
        s.time = t_;

        const double x = uniform() * total;
        if (x < limit_rate_) {
            s.kind = Step::Kind::Limit;
            double acc = 0;
            std::size_t i = 0;
            for (; i + 1 < cand_.size(); ++i) {
                acc += cand_[i].rate;
                if (x < acc) break;
            }
            s.side = cand_[i].side;
            s.qty = draw_size(p_.mean_limit_size);
            s.id = ++next_id_;
            book_.submit({s.id, s.side, OrderType::Limit, cand_[i].price, s.qty}, out);
            observe(out, s);
            // A non-crossing limit order always rests in full; if the model ever let one trade, only
            // the unfilled remainder rests.
            const Qty left = s.qty - s.traded;
            if (left > 0) add_live(s.id, left);
        } else if (x < limit_rate_ + market_rate) {
            s.kind = Step::Kind::Market;
            s.side = x < limit_rate_ + p_.mu ? Side::Buy : Side::Sell;
            s.qty = draw_size(p_.mean_market_size);
            s.id = ++next_id_;
            book_.submit({s.id, s.side, OrderType::Market, 0, s.qty}, out);
            observe(out, s);
        } else {
            s.kind = Step::Kind::Cancel;
            const Live victim = live_[below(live_.size())];
            s.id = victim.id;
            s.qty = victim.qty;
            book_.cancel(victim.id, out);
            remove_live(victim.id);
        }
        s.mid_after = mid();
        return s;
    }

    const OrderBook& book() const { return book_; }
    double time() const { return t_; }
    const CstParams& params() const { return p_; }
    std::size_t live_orders() const { return live_.size(); }
    Qty tracked_volume() const {
        Qty sum = 0;
        for (const Live& l : live_) sum += l.qty;
        return sum;
    }

    // Mid-price in ticks (half-tick resolution); keeps the last defined value if a side is empty.
    double mid() {
        const auto bb = book_.best_bid();
        const auto ba = book_.best_ask();
        if (bb && ba) last_mid_ = 0.5 * static_cast<double>(*bb + *ba);
        return last_mid_;
    }

private:
    struct Live {
        OrderId id;
        Qty qty;
    };
    struct Candidate {
        Side side;
        Price price;
        double rate;
    };

    double uniform() { return static_cast<double>(rng_() >> 11) * (1.0 / 9007199254740992.0); }
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(rng_() % n); }

    Qty draw_size(double mean) {
        if (mean <= 1.0) return 1;
        const double p = 1.0 / mean;
        return 1 + static_cast<Qty>(std::floor(std::log1p(-uniform()) / std::log1p(-p)));
    }

    // Every price a limit order can currently arrive at, with its Poisson rate lambda(d).
    void build_candidates() {
        cand_.clear();
        limit_rate_ = 0;
        const double m = last_mid_;
        const auto bb = book_.best_bid();
        const auto ba = book_.best_ask();
        const Price fl = static_cast<Price>(std::floor(m)), ce = static_cast<Price>(std::ceil(m));

        const Price buy_hi = ba ? *ba - 1 : fl;
        const Price buy_lo = std::max<Price>(1, fl - p_.depth);
        for (Price px = buy_lo; px <= buy_hi; ++px) push(Side::Buy, px, m);

        const Price sell_lo = bb ? *bb + 1 : ce;
        const Price sell_hi = ce + p_.depth;
        for (Price px = sell_lo; px <= sell_hi; ++px) push(Side::Sell, px, m);
    }
    void push(Side side, Price px, double m) {
        int d = static_cast<int>(std::ceil(std::fabs(m - static_cast<double>(px)) - 1e-9));
        d = std::max(1, std::min(d, static_cast<int>(rate_.size()) - 1));
        const double r = rate_[static_cast<std::size_t>(d)];
        cand_.push_back({side, px, r});
        limit_rate_ += r;
    }

    void seed_order(Side side, Price px, Qty qty, std::vector<Event>& scratch) {
        scratch.clear();
        const OrderId id = ++next_id_;
        book_.submit({id, side, OrderType::Limit, px, qty}, scratch);
        add_live(id, qty);
    }

    // Fold the engine's events back into the tracked set of resting orders and the step summary.
    void observe(const std::vector<Event>& out, Step& s) {
        for (const Event& e : out) {
            if (e.type != EventType::Trade) continue;
            ++s.trades;
            s.traded += e.qty;
            const auto it = pos_.find(e.resting_id);
            if (it == pos_.end()) continue;
            live_[it->second].qty -= e.qty;
            if (live_[it->second].qty <= 0) {
                ++s.orders_filled;
                remove_live(e.resting_id);
            }
        }
    }

    void add_live(OrderId id, Qty qty) {
        pos_[id] = live_.size();
        live_.push_back({id, qty});
    }
    void remove_live(OrderId id) {
        const auto it = pos_.find(id);
        const std::size_t i = it->second;
        pos_.erase(it);
        if (i + 1 != live_.size()) {
            live_[i] = live_.back();
            pos_[live_[i].id] = i;
        }
        live_.pop_back();
    }

    CstParams p_;
    std::mt19937_64 rng_;
    OrderBook book_;
    std::vector<double> rate_;  // rate_[d] = k / d^alpha
    std::vector<Candidate> cand_;
    double limit_rate_ = 0;
    std::vector<Live> live_;
    std::unordered_map<OrderId, std::size_t> pos_;
    OrderId next_id_ = 0;
    double t_ = 0;
    double last_mid_;
};

}  // namespace lob::sim
