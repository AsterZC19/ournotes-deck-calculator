#include "event.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <functional>
#include <limits>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>

namespace deckcalc {
namespace {
struct Yield {
    double cp = 0, pt = 0, shop = 0;
};
struct PhaseSearchStats {
    int64_t complete_formations = 0;
    int64_t index_evaluations = 0;
    int64_t absolute_score_evaluations = 0;
    int64_t dominated_before_evaluation = 0;
    int64_t duplicate_formations = 0;
    int64_t leaders_seeded = 0;
    int64_t score_seeds = 0;
    int64_t bound_nodes = 0, reward_pruned_branches = 0, infeasible_branches = 0;
    int64_t seed_formations = 0, cached_snapshot_nodes = 0;
    int64_t member_groups = 0, bounded_member_groups = 0, pruned_member_prefixes = 0;
    bool score_bound_enabled = false, reward_ceiling_certified = false, phase_cache_hit = false;
    int64_t coupled_bound_nodes = 0, coupled_pruned_branches = 0;
    int64_t cp_distribution_pruned_candidates = 0, cp_distribution_pruned_branches = 0;
    double score_ceiling = std::numeric_limits<double>::infinity();
    Json to_json() const {
        Json out = Json::object();
        out.set("complete_formations", Json(complete_formations));
        out.set("index_evaluations", Json(index_evaluations));
        out.set("absolute_score_evaluations", Json(absolute_score_evaluations));
        out.set("dominated_before_evaluation", Json(dominated_before_evaluation));
        out.set("duplicate_formations", Json(duplicate_formations));
        out.set("leaders_seeded", Json(leaders_seeded));
        out.set("score_seeds", Json(score_seeds));
        out.set("bound_nodes", Json(bound_nodes));
        out.set("reward_pruned_branches", Json(reward_pruned_branches));
        out.set("infeasible_branches", Json(infeasible_branches));
        out.set("seed_formations", Json(seed_formations));
        out.set("cached_snapshot_nodes", Json(cached_snapshot_nodes));
        out.set("member_groups", Json(member_groups));
        out.set("bounded_member_groups", Json(bounded_member_groups));
        out.set("pruned_member_prefixes", Json(pruned_member_prefixes));
        out.set("score_bound_enabled", Json(score_bound_enabled));
        out.set("reward_ceiling_certified", Json(reward_ceiling_certified));
        out.set("phase_cache_hit", Json(phase_cache_hit));
        out.set("coupled_bound_nodes", Json(coupled_bound_nodes));
        out.set("coupled_pruned_branches", Json(coupled_pruned_branches));
        out.set("cp_distribution_pruned_candidates", Json(cp_distribution_pruned_candidates));
        out.set("cp_distribution_pruned_branches", Json(cp_distribution_pruned_branches));
        out.set("score_ceiling_certified", Json(std::isfinite(score_ceiling)));
        out.set("score_ceiling", std::isfinite(score_ceiling) ? Json(score_ceiling) : Json());
        return out;
    }
};
struct Candidate {
    Formation formation;
    Evaluation score;
    Yield yield;
    int score_rank = 0;
    Json rank_distribution;
    std::map<int64_t, double> cp_distribution;
    std::map<int64_t, int64_t> cp_counts;
};
bool cp_dominates(const Candidate &a, const Candidate &b) {
    int64_t na = 0, nb = 0;
    for (const auto &[cp, count] : a.cp_counts)
        na += count;
    for (const auto &[cp, count] : b.cp_counts)
        nb += count;
    if (na <= 0 || nb <= 0 || na > 40320 || nb > 40320)
        return false;
    auto ia = a.cp_counts.begin(), ib = b.cp_counts.begin();
    int64_t ca = 0, cb = 0;
    // Integer CDF comparisons avoid rounding away a rare adverse CP outcome.
    while (ia != a.cp_counts.end() || ib != b.cp_counts.end()) {
        const int64_t cp = ia == a.cp_counts.end()   ? ib->first
                           : ib == b.cp_counts.end() ? ia->first
                                                     : std::min(ia->first, ib->first);
        if (ia != a.cp_counts.end() && ia->first == cp) {
            ca += ia->second;
            ++ia;
        }
        if (ib != b.cp_counts.end() && ib->first == cp) {
            cb += ib->second;
            ++ib;
        }
        if (ca * nb > cb * na)
            return false;
    }
    return true;
}
struct FiniteCP {
    double plays, remaining;
    Json distribution;
};
FiniteCP finite_cp(const Candidate &candidate, uint64_t runs, int64_t initial, int64_t cost) {
    if (cost > 0 && cost <= 4096) {
        const size_t n = static_cast<size_t>(cost);
        using DenseLaw = std::vector<long double>;
        auto multiply_dense = [&](const DenseLaw &a, const DenseLaw &b) {
            DenseLaw result(n, 0.0L);
            for (size_t x = 0; x < n; ++x) {
                const long double p = a[x];
                if (p == 0.0L)
                    continue;
                for (size_t y = 0; y < n; ++y) {
                    const long double q = b[y];
                    if (q == 0.0L)
                        continue;
                    const size_t idx = (x + y < n) ? (x + y) : (x + y - n);
                    result[idx] += p * q;
                }
            }
            return result;
        };
        DenseLaw increment(n, 0.0L), remainder(n, 0.0L);
        remainder[static_cast<size_t>(initial % cost)] = 1.0L;
        long double mean = 0, law_mass = 0;
        for (const auto &[cp, probability] : candidate.cp_distribution) {
            increment[static_cast<size_t>(cp % cost)] += probability;
            mean += static_cast<long double>(cp) * probability;
            law_mass += probability;
        }
        mean /= law_mass;
        for (long double &probability : increment)
            probability /= law_mass;
        const uint64_t count = runs;
        while (runs) {
            if (runs & 1)
                remainder = multiply_dense(remainder, increment);
            runs >>= 1;
            if (runs)
                increment = multiply_dense(increment, increment);
        }
        long double remaining = 0, mass = 0;
        for (size_t cp = 0; cp < n; ++cp) {
            const long double probability = remainder[cp];
            if (probability == 0.0L)
                continue;
            remaining += static_cast<long double>(cp) * probability;
            mass += probability;
        }
        remaining /= mass;
        Json distribution = Json::array();
        for (size_t cp = 0; cp < n; ++cp) {
            const long double probability = remainder[cp];
            if (probability == 0.0L)
                continue;
            Json row = Json::object();
            row.set("cp", Json(static_cast<int64_t>(cp)));
            row.set("probability", Json(double(probability / mass)));
            distribution.push_back(std::move(row));
        }
        return {double((initial + count * mean - remaining) / cost), double(remaining),
                std::move(distribution)};
    }
    using Law = std::map<int64_t, long double>;
    auto multiply = [&](const Law &a, const Law &b) {
        Law result;
        for (const auto &[x, p] : a)
            for (const auto &[y, q] : b)
                result[(x + y) % cost] += p * q;
        return result;
    };
    Law increment, remainder{{initial % cost, 1}};
    long double mean = 0, law_mass = 0;
    for (const auto &[cp, probability] : candidate.cp_distribution) {
        increment[cp % cost] += probability;
        mean += static_cast<long double>(cp) * probability;
        law_mass += probability;
    }
    mean /= law_mass;
    for (auto &[cp, probability] : increment)
        probability /= law_mass;
    const uint64_t count = runs;
    // Track CP remainders; the mean total determines expected whole challenge runs.
    while (runs) {
        if (runs & 1)
            remainder = multiply(remainder, increment);
        runs >>= 1;
        if (runs)
            increment = multiply(increment, increment);
    }
    long double remaining = 0, mass = 0;
    for (const auto &[cp, probability] : remainder) {
        remaining += cp * probability;
        mass += probability;
    }
    remaining /= mass;
    Json distribution = Json::array();
    for (const auto &[cp, probability] : remainder) {
        Json row = Json::object();
        row.set("cp", Json(cp));
        row.set("probability", Json(double(probability / mass)));
        distribution.push_back(std::move(row));
    }
    return {double((initial + count * mean - remaining) / cost), double(remaining),
            std::move(distribution)};
}
double positive(const Json &j, const char *key, double fallback) {
    double n = num_field(j, key, fallback);
    if (!std::isfinite(n) || n < 0)
        throw SpecError(std::string("event 非负数值无效: ") + key);
    return n;
}
double value(const Json &rows, int rank, const char *field) {
    double result = 0;
    for (const auto &row : rows.items())
        if (int_field(row, "rank") == rank)
            result += positive(row, field, 0);
    return result;
}
const Json &boost(const Json &rows, int cost) {
    for (const auto &row : rows.items())
        if (int_field(row, "cost") == cost)
            return row;
    throw SpecError("event 消耗档位不存在: " + std::to_string(cost));
}
struct PhaseRewards {
    struct Item {
        double count, probability;
    };
    double base_pt = 0, base_cp = 0, pt_rate = 1, cp_rate = 1, reward_rate = 1;
    int cp_bonus_source = 0;
    std::vector<Item> items;
    PhaseRewards(const Engine &engine, const std::string &phase, int rank) {
        const Json &e = engine.problem().raw.at("event");
        const Json &a = e.at("assumptions");
        const Json &p = e.at(phase);
        const Json &b =
            boost(e.at(phase == "normal" ? "normal_boosts" : "challenge_boosts"),
                  int_field(a, phase == "normal" ? "normal_boost_cost" : "challenge_cp_cost"));
        pt_rate = positive(b, "pt_rate", 1);
        reward_rate = positive(b, "reward_rate", 1);
        base_pt = value(p.at("pt"), rank, "value");
        int resource_id = int_field(a, "shop_resource_id", 0),
            resource_type = int_field(a, "shop_resource_type", 1);
        for (const auto &row : p.at("rewards").items()) {
            if (int_field(row, "rank") != rank)
                continue;
            if (resource_id && (int_field(row, "resource_id") != resource_id ||
                                int_field(row, "resource_type") != resource_type))
                continue;
            double probability = positive(row, "probability_bp", 10000) / 10000;
            if (probability > 1)
                throw SpecError("event 概率超过 10000bp");
            items.push_back(Item{positive(row, "count", 0), probability});
        }
        if (phase == "normal") {
            std::string source = str_field(a, "cp_bonus_source", "none");
            if (source != "none" && source != "pt" && source != "drop")
                throw SpecError("cp_bonus_source 必须为 none/pt/drop");
            cp_bonus_source = source == "pt" ? 1 : source == "drop" ? 2 : 0;
            cp_rate = positive(a, "cp_boost_rate", reward_rate);
            base_cp = value(p.at("cp"), rank, "value");
        }
    }
    Yield calculate(double pt, double drop) const {
        Yield y;
        y.pt = std::floor(base_pt * pt_rate * (1 + pt / 10000));
        double cp_bonus = cp_bonus_source == 1 ? pt : cp_bonus_source == 2 ? drop : 0;
        y.cp = std::floor(base_cp * cp_rate * (1 + cp_bonus / 10000));
        for (const Item &item : items)
            y.shop += std::floor(item.count * reward_rate * (1 + drop / 10000)) * item.probability;
        return y;
    }
};
struct CardBonus {
    double pt = 0, drop = 0;
};
std::map<int64_t, CardBonus> card_bonuses(const Engine &engine, const char *key) {
    auto check_nonneg = [](double n, const char *field) {
        if (!std::isfinite(n) || n < 0)
            throw SpecError(std::string("event 非负数值无效: ") + field);
        return n;
    };
    std::map<int64_t, CardBonus> out;
    if (std::string(key) == "members") {
        for (const auto &card : engine.problem().catalog.members)
            out.emplace(card.id,
                        CardBonus{check_nonneg(card.event_pt_bonus_bp, "event_pt_bonus_bp"),
                                  check_nonneg(card.event_drop_bonus_bp, "event_drop_bonus_bp")});
    } else {
        for (const auto &card : engine.problem().catalog.snapshots)
            out.emplace(card.id,
                        CardBonus{check_nonneg(card.event_pt_bonus_bp, "event_pt_bonus_bp"),
                                  check_nonneg(card.event_drop_bonus_bp, "event_drop_bonus_bp")});
    }
    return out;
}
Json yield_json(const Yield &y) {
    Json j = Json::object();
    j.set("cp", Json(y.cp));
    j.set("pt", Json(y.pt));
    j.set("shop_currency_expected", Json(y.shop));
    return j;
}
Json candidate_json(const Candidate &c) {
    Json j = c.score.to_json(false, false, 0);
    j.set("formation", dump_formation(c.formation));
    j.set("yield", yield_json(c.yield));
    j.set("score_rank", Json(c.score_rank));
    if (!c.rank_distribution.is_null())
        j.set("score_rank_distribution", c.rank_distribution);
    return j;
}
bool dominates(const Yield &a, const Yield &b) {
    return a.cp >= b.cp && a.pt >= b.pt && a.shop >= b.shop &&
           (a.cp > b.cp || a.pt > b.pt || a.shop > b.shop);
}
std::vector<Candidate> search(const Engine &engine, const RankOptions &options,
                              const std::string &phase, double seconds, bool &complete,
                              PhaseSearchStats &stats) {
    complete = options.method == "exact";
    auto start = std::chrono::steady_clock::now();
    auto expired = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >=
               seconds;
    };
    const Json &a = engine.problem().raw.at("event").at("assumptions");
    int rank = int_field(a, "score_rank", 0);
    if (rank < 2 || rank > 7)
        throw SpecError("event.assumptions.score_rank 必须为 2..7");
    double min_index = positive(a, "minimum_index", 0);
    if (phase == "challenge") {
        if (const Json *ids = engine.problem().raw.at("event").find("challenge_music_ids")) {
            bool found = false;
            for (const auto &id : ids->items())
                if (id.as_int64() == engine.problem().song.id)
                    found = true;
            if (!found)
                throw SpecError("课题曲不属于该活动，请使用 --challenge-problem");
        }
    }
    const std::string rank_mode = str_field(a, "score_rank_mode", "fixed");
    if (rank_mode != "fixed" && rank_mode != "estimated_score")
        throw SpecError("score_rank_mode 必须为 fixed/estimated_score");
    std::vector<PhaseRewards> reward_models;
    for (int r = 2; r <= 7; ++r)
        reward_models.emplace_back(engine, phase, r);
    const PhaseRewards &reward_model = reward_models[rank_mode == "estimated_score" ? 5 : rank - 2];
    const Json *rank_rows = engine.problem().raw.at("event").find("score_ranks");
    if (rank_mode == "estimated_score") {
        if (!engine.problem().settings.score.level_alpha.has_value())
            throw SpecError("预测档位需要显式提供 score_model.level_alpha；其值仍须实测校准");
        if (!rank_rows || rank_rows->items().empty())
            throw SpecError("预测档位需要 event.score_ranks 阈值表");
        bool base_rank = false;
        std::map<int, double> thresholds;
        for (const auto &row : rank_rows->items()) {
            int r = int_field(row, "rank");
            if (r < 2 || r > 7)
                throw SpecError("score_ranks.rank 必须为 2..7");
            if (!row.find("required_score"))
                throw SpecError("score_ranks 缺少 required_score");
            double threshold = positive(row, "required_score", 0);
            if (!thresholds.emplace(r, threshold).second)
                throw SpecError("score_ranks 的 rank 不能重复");
            if (r == 2 && threshold == 0)
                base_rank = true;
        }
        if (!base_rank)
            throw SpecError("score_ranks 需要 rank=2、required_score=0 的基础档位");
        double previous = -1;
        for (const auto &entry : thresholds) {
            if (entry.second <= previous)
                throw SpecError("score_ranks 的分数门槛必须随 rank 严格递增");
            previous = entry.second;
        }
    }
    const auto member_bonuses = card_bonuses(engine, "members");
    const auto snapshot_bonuses = card_bonuses(engine, "snapshots");
    const std::set<int64_t> required_member_ids(
        engine.problem().constraints.required_members.begin(),
        engine.problem().constraints.required_members.end());
    const std::set<int64_t> required_snapshot_ids(
        engine.problem().constraints.required_snapshots.begin(),
        engine.problem().constraints.required_snapshots.end());
    std::vector<Candidate> pool;

    auto leaders = engine.problem().leader_candidates();
    leaders.erase(std::remove_if(leaders.begin(), leaders.end(),
                                 [&](const Member *m) {
                                     return !options.leaders.empty() &&
                                            std::find(options.leaders.begin(),
                                                      options.leaders.end(),
                                                      m->id) == options.leaders.end();
                                 }),
                  leaders.end());
    std::stable_sort(leaders.begin(), leaders.end(), [&](const Member *l, const Member *r) {
        return member_bonuses.at(l->id).pt > member_bonuses.at(r->id).pt;
    });
    using FormationKey = std::pair<int64_t, std::vector<std::pair<int64_t, int64_t>>>;
    auto formation_key = [](const Formation &f) {
        FormationKey key{f.leader, {}};
        for (const auto &slot : f.slots)
            key.second.emplace_back(slot.member, slot.snapshot);
        std::sort(key.second.begin(), key.second.end());
        return key;
    };
    std::set<FormationKey> evaluated;
    const bool fixed_rank = rank_mode == "fixed";
    const bool mean_rewards = options.objective == "mean_score";
    const bool finite_random_cp =
        mean_rewards && phase == "normal" && (a.find("normal_runs") || a.find("boost_budget")) &&
        !fixed_rank &&
        std::any_of(reward_models.begin(), reward_models.end(), [&](const PhaseRewards &model) {
            return model.base_cp != reward_models.front().base_cp;
        });
    auto finalize = [&]() {
        for (auto &candidate : pool) {
            if (!candidate.score.has_estimated &&
                engine.problem().settings.score.level_alpha.has_value()) {
                engine.populate_estimated_score(candidate.score);
                ++stats.absolute_score_evaluations;
            }
        }
    };
    auto finite_envelope_covered_in = [&](const std::vector<Candidate> &src, const Yield &envelope) {
        return std::any_of(src.begin(), src.end(), [&](const Candidate &candidate) {
            return !candidate.cp_counts.empty() &&
                   candidate.cp_counts.begin()->first >= envelope.cp &&
                   candidate.yield.pt >= envelope.pt && candidate.yield.shop >= envelope.shop;
        });
    };
    auto finite_envelope_covered = [&](const Yield &envelope) {
        return finite_envelope_covered_in(pool, envelope);
    };
    NativeScoreBound score_bound;
    if (!fixed_rank) {
        bool supported = true;
        try {
            engine.validate_theoretical_scope();
        } catch (const SpecError &) {
            supported = false;
        }
        if (supported) {
            const auto &chart = engine.chart();
            const int team_sz = engine.team_size();
            const auto &durations = engine.durations();
            const auto &boosts = engine.boosts();
            const auto &skill_times = engine.problem().chart.skill_times_ms;
            std::vector<std::vector<float>> maxima(
                static_cast<size_t>(team_sz), std::vector<float>(chart.times.size(), 0.0f));
            for (size_t m = 0; m < engine.members().size(); ++m) {
                if (durations[m].empty())
                    continue;
                const int64_t duration =
                    *std::max_element(durations[m].begin(), durations[m].end());
                const float value = static_cast<float>(boosts[m]);
                for (int k = 0; k < team_sz && static_cast<size_t>(k) < skill_times.size(); ++k) {
                    const int64_t skill_start = skill_times[static_cast<size_t>(k)];
                    const int64_t skill_end = skill_start + duration;
                    const size_t lo = static_cast<size_t>(
                        std::lower_bound(chart.times.begin(), chart.times.end(), skill_start) -
                        chart.times.begin());
                    const size_t hi = static_cast<size_t>(
                        std::lower_bound(chart.times.begin() + static_cast<ptrdiff_t>(lo),
                                         chart.times.end(), skill_end) -
                        chart.times.begin());
                    for (size_t i = lo; i < hi; ++i)
                        maxima[static_cast<size_t>(k)][i] =
                            std::max(maxima[static_cast<size_t>(k)][i], value);
                }
            }
            std::vector<float> live_bound(chart.times.size());
            for (size_t i = 0; i < chart.times.size(); ++i) {
                double sum = 0.0;
                for (int k = 0; k < team_sz; ++k)
                    sum += maxima[static_cast<size_t>(k)][i];
                sum *= 1 + (team_sz + 1) * std::numeric_limits<float>::epsilon();
                live_bound[i] = std::nextafter(static_cast<float>(sum),
                                               std::numeric_limits<float>::infinity());
            }
            score_bound = engine.linear_score_bound(live_bound);
            stats.score_bound_enabled = score_bound.enabled;
        }
    }
    const size_t snapshot_count = engine.snapshots().size();
    auto retain_into = [&](std::vector<Candidate> &out_pool, PhaseSearchStats &out_stats,
                           bool &out_complete, Formation formation, double pt, double drop,
                           double power = -1.0) {
        if (options.method != "exact" && !evaluated.insert(formation_key(formation)).second) {
            ++out_stats.duplicate_formations;
            return;
        }
        ++out_stats.complete_formations;
        auto yield_dominated = [&](const PhaseRewards &model) {
            const Yield possible = model.calculate(pt, drop);
            return std::any_of(out_pool.begin(), out_pool.end(), [&](const Candidate &other) {
                return dominates(other.yield, possible);
            });
        };
        Yield envelope;
        for (const auto &model : reward_models) {
            const Yield possible = model.calculate(pt, drop);
            envelope.cp = std::max(envelope.cp, possible.cp);
            envelope.pt = std::max(envelope.pt, possible.pt);
            envelope.shop = std::max(envelope.shop, possible.shop);
        }
        const bool envelope_dominated =
            std::any_of(out_pool.begin(), out_pool.end(),
                        [&](const Candidate &other) { return dominates(other.yield, envelope); });
        if (finite_random_cp
                ? finite_envelope_covered_in(out_pool, envelope)
                : (fixed_rank     ? yield_dominated(reward_models[rank - 2])
                   : mean_rewards ? envelope_dominated
                                  : std::all_of(reward_models.begin(), reward_models.end(),
                                                yield_dominated))) {
            ++out_stats.dominated_before_evaluation;
            return;
        }
        auto retain_score = [&](Evaluation score, Formation scored_formation,
                                const Yield *expected = nullptr, Json distribution = Json()) {
            if (score.index < min_index)
                return;
            for (auto &slot : scored_formation.slots)
                for (const auto &eval_slot : score.slots)
                    if (slot.member == eval_slot.member)
                        slot.trigger = eval_slot.trigger;
            int result_rank = rank;
            if (!fixed_rank) {
                double total = num_field(score.estimated_score, "total");
                result_rank = 2;
                for (const auto &row : rank_rows->items())
                    if (total >= num_field(row, "required_score") &&
                        int_field(row, "rank") > result_rank)
                        result_rank = int_field(row, "rank");
            }
            Yield realized =
                expected ? *expected : reward_models[result_rank - 2].calculate(pt, drop);
            Candidate c{scored_formation,
                        std::move(score),
                        realized,
                        expected ? 0 : result_rank,
                        std::move(distribution),
                        {},
                        {}};
            auto cp_integer = [](double cp) {
                if (!std::isfinite(cp) || cp < 0 || cp > 9007199254740991.0 || cp != std::floor(cp))
                    throw SpecError("CP 奖励超出安全整数范围");
                return static_cast<int64_t>(cp);
            };
            if (c.rank_distribution.is_null()) {
                c.cp_distribution[cp_integer(realized.cp)] = 1;
                c.cp_counts[cp_integer(realized.cp)] = 1;
            } else
                for (const auto &row : c.rank_distribution.items()) {
                    const double cp =
                        reward_models[int_field(row, "rank") - 2].calculate(pt, drop).cp;
                    c.cp_distribution[cp_integer(cp)] += num_field(row, "probability");
                    c.cp_counts[cp_integer(cp)] += int_field(row, "orders");
                }
            auto covers = [&](const Candidate &lhs, const Candidate &rhs) {
                return dominates(lhs.yield, rhs.yield) &&
                       (!finite_random_cp || cp_dominates(lhs, rhs));
            };
            bool dominated = false;
            for (const auto &other : out_pool)
                if (covers(other, c)) {
                    dominated = true;
                    if (finite_random_cp)
                        ++out_stats.cp_distribution_pruned_candidates;
                    break;
                }
            if (dominated)
                return;
            out_pool.erase(std::remove_if(out_pool.begin(), out_pool.end(),
                                          [&](const Candidate &o) {
                                              const bool removed = covers(c, o);
                                              if (removed && finite_random_cp)
                                                  ++out_stats.cp_distribution_pruned_candidates;
                                              return removed;
                                          }),
                           out_pool.end());

            auto equal = std::find_if(out_pool.begin(), out_pool.end(), [&](const Candidate &o) {
                return (!finite_random_cp || o.cp_distribution == c.cp_distribution) &&
                       o.yield.cp == c.yield.cp && o.yield.pt == c.yield.pt &&
                       o.yield.shop == c.yield.shop;
            });
            if (equal == out_pool.end())
                out_pool.push_back(std::move(c));
            else if (c.score.index > equal->score.index)
                *equal = std::move(c);
        };
        EvalOptions evaluation_options;
        evaluation_options.calculate_score = !fixed_rank;
        if (fixed_rank) {
            ++out_stats.index_evaluations;
            retain_score(engine.evaluate(formation, evaluation_options), formation);
            return;
        }
        if (mean_rewards) {
            double s_base = -1.0;
            double s_upper = out_stats.score_ceiling;
            int64_t f_power = power >= 0 ? static_cast<int64_t>(power) : -1;
            const bool leader_formation = engine.rules().leader_has_formation_conditions(
                *engine.index().member_by_id.at(formation.leader));
            if (f_power < 0 || leader_formation) {
                EvalOptions po;
                po.order_search = "given";
                po.calculate_score = false;
                po.validate = false;
                f_power = engine.evaluate(formation, po).power;
            }
            if (score_bound.enabled && engine.fast_score_applicable()) {
                s_base = engine.native_min_score(f_power, formation);
            }
            if (score_bound.enabled) {
                double slot_gain_sum = 0;
                for (const auto &slot : formation.slots) {
                    size_t m = engine.member_pos(slot.member);
                    size_t snap = engine.snapshot_pos(slot.snapshot);
                    double max_k = 0;
                    for (int k = 0; k < engine.team_size(); ++k)
                        max_k = std::max(max_k, score_bound.gains[m * snapshot_count + snap][k]);
                    slot_gain_sum += max_k;
                }
                const double bound = NativeScoreBound::upper(
                    static_cast<double>(f_power), slot_gain_sum, score_bound.base,
                    score_bound.max_power, engine.team_size(), engine.chart().times.size());
                s_upper = std::min(s_upper, bound);
            }
            int rank_lower = 2, rank_upper = 7;
            if (s_base >= 0) {
                rank_lower = 2;
                for (const auto &row : rank_rows->items())
                    if (s_base >= num_field(row, "required_score"))
                        rank_lower = std::max(rank_lower, static_cast<int>(int_field(row, "rank")));
            }
            if (std::isfinite(s_upper)) {
                rank_upper = 2;
                for (const auto &row : rank_rows->items())
                    if (s_upper >= num_field(row, "required_score"))
                        rank_upper = std::max(rank_upper, static_cast<int>(int_field(row, "rank")));
            }
            // Envelope across reachable ranks stays sound even when CP/rewards are non-monotonic.
            Yield range_envelope;
            bool has_range_yield = false;
            for (const auto &row : rank_rows->items()) {
                const int r = static_cast<int>(int_field(row, "rank"));
                if (r < rank_lower || r > rank_upper)
                    continue;
                const Yield y = reward_models[static_cast<size_t>(r - 2)].calculate(pt, drop);
                if (!has_range_yield) {
                    range_envelope = y;
                    has_range_yield = true;
                } else {
                    range_envelope.cp = std::max(range_envelope.cp, y.cp);
                    range_envelope.pt = std::max(range_envelope.pt, y.pt);
                    range_envelope.shop = std::max(range_envelope.shop, y.shop);
                }
            }
            if (!has_range_yield) {
                range_envelope =
                    reward_models[static_cast<size_t>(rank_upper - 2)].calculate(pt, drop);
            }
            const bool range_dominated =
                finite_random_cp
                    ? finite_envelope_covered_in(out_pool, range_envelope)
                    : std::any_of(out_pool.begin(), out_pool.end(), [&](const Candidate &other) {
                          return dominates(other.yield, range_envelope);
                      });
            if (range_dominated) {
                ++out_stats.dominated_before_evaluation;
                return;
            }
            int orders = 1;
            for (int i = 2; i <= engine.team_size(); ++i)
                orders *= i;
            if (s_base >= 0 && rank_lower == rank_upper && min_index <= 0 &&
                engine.team_size() <= 5 && score_bound.enabled) {
                const Yield exact_yield =
                    reward_models[static_cast<size_t>(rank_lower - 2)].calculate(pt, drop);
                Evaluation representative = engine.evaluate_mean(formation, false);
                ++out_stats.index_evaluations;
                ++out_stats.absolute_score_evaluations;
                Json distribution = Json::array();
                Json row = Json::object();
                row.set("rank", Json(rank_lower));
                row.set("orders", Json(orders));
                row.set("probability", Json(1.0));
                distribution.push_back(std::move(row));
                retain_score(std::move(representative), formation, &exact_yield,
                             std::move(distribution));
                return;
            }
            Yield sum;
            int count = 0;
            double score_sum = 0;
            double maximum = -std::numeric_limits<double>::infinity();
            double minimum = std::numeric_limits<double>::infinity();
            bool feasible = true;
            std::map<int, int> ranks;
            std::vector<int> best_permutation;
            const bool finished = engine.for_each_score_order_fast(
                formation, [&](double total, double index, const std::vector<int> &permutation) {
                    if (expired())
                        return false;
                    ++out_stats.index_evaluations;
                    ++out_stats.absolute_score_evaluations;
                    if (index < min_index)
                        feasible = false;
                    int achieved = 2;
                    for (const auto &row : rank_rows->items())
                        if (total >= num_field(row, "required_score"))
                            achieved = std::max(achieved, static_cast<int>(int_field(row, "rank")));
                    const Yield y = reward_models[achieved - 2].calculate(pt, drop);
                    sum.cp += y.cp;
                    sum.pt += y.pt;
                    sum.shop += y.shop;
                    score_sum += total;
                    ++ranks[achieved];
                    if (total > maximum) {
                        maximum = total;
                        best_permutation = permutation;
                    }
                    minimum = std::min(minimum, total);
                    ++count;
                    return true;
                });
            if (!finished) {
                out_complete = false;
                return;
            }
            if (count == 0 || !feasible)
                return;
            sum.cp /= count;
            sum.pt /= count;
            sum.shop /= count;
            Formation best_formation = formation;
            for (size_t i = 0; i < best_formation.slots.size() && i < best_permutation.size(); ++i)
                best_formation.slots[i].trigger = best_permutation[i] + 1;
            EvalOptions rep_options;
            rep_options.order_search = "given";
            rep_options.validate = false;
            Evaluation representative = engine.evaluate(best_formation, rep_options);
            ++out_stats.index_evaluations;
            ++out_stats.absolute_score_evaluations;
            representative.ranking_objective = "mean_score";
            representative.ranking_score = score_sum / count;
            representative.has_order = true;
            representative.order_analysis = Json::object();
            representative.order_analysis.set("activation_order", Json("random_permutation"));
            representative.order_analysis.set("best_order_is_controllable", Json(false));
            representative.order_analysis.set("mean_score", Json(score_sum / count));
            representative.order_analysis.set("best_score", Json(maximum));
            representative.order_analysis.set("worst_score", Json(minimum));
            representative.order_analysis.set("score_permutations", Json(count));
            representative.order_analysis.set("order_search_complete", Json(true));
            Json distribution = Json::array();
            for (const auto &[achieved, occurrences] : ranks) {
                Json row = Json::object();
                row.set("rank", Json(achieved));
                row.set("orders", Json(occurrences));
                row.set("probability", Json(double(occurrences) / count));
                distribution.push_back(std::move(row));
            }
            retain_score(std::move(representative), formation, &sum, std::move(distribution));
            return;
        }
        // Best-order objective: keep only the highest-index witness per achieved rank.
        struct RankWitness {
            bool found = false;
            double best_index = -std::numeric_limits<double>::infinity();
            std::vector<int> permutation;
        };
        std::array<RankWitness, 6> best_by_rank{};
        const bool finished = engine.for_each_score_order_fast(
            formation, [&](double total, double index, const std::vector<int> &permutation) {
                if (expired())
                    return false;
                ++out_stats.index_evaluations;
                ++out_stats.absolute_score_evaluations;
                if (index < min_index)
                    return true;
                int achieved = 2;
                for (const auto &row : rank_rows->items())
                    if (total >= num_field(row, "required_score"))
                        achieved = std::max(achieved, static_cast<int>(int_field(row, "rank")));
                auto &witness = best_by_rank[static_cast<size_t>(achieved - 2)];
                if (!witness.found || index > witness.best_index) {
                    witness.found = true;
                    witness.best_index = index;
                    witness.permutation = permutation;
                }
                return true;
            });
        if (!finished) {
            out_complete = false;
            return;
        }
        for (int r = 2; r <= 7; ++r) {
            const auto &witness = best_by_rank[static_cast<size_t>(r - 2)];
            if (!witness.found)
                continue;
            const Yield y = reward_models[static_cast<size_t>(r - 2)].calculate(pt, drop);
            if (std::any_of(out_pool.begin(), out_pool.end(),
                            [&](const Candidate &other) { return dominates(other.yield, y); }))
                continue;
            Formation witness_formation = formation;
            for (size_t i = 0; i < witness_formation.slots.size() && i < witness.permutation.size();
                 ++i)
                witness_formation.slots[i].trigger = witness.permutation[i] + 1;
            EvalOptions rep_options;
            rep_options.order_search = "given";
            rep_options.validate = false;
            retain_score(engine.evaluate(witness_formation, rep_options), witness_formation);
        }
    };
    auto retain = [&](Formation formation, double pt, double drop, double power = -1.0) {
        retain_into(pool, stats, complete, std::move(formation), pt, drop, power);
    };
    if (options.method == "exact") {
        if (engine.members().size() < static_cast<size_t>(engine.team_size()) ||
            engine.snapshots().empty() ||
            (engine.problem().constraints.distinct_snapshots &&
             engine.snapshots().size() < static_cast<size_t>(engine.team_size())))
            return pool;
        auto upwards = [&](double v) {
            return std::nextafter(
                v * (1 + (2 * engine.team_size() + 8) * std::numeric_limits<double>::epsilon()),
                std::numeric_limits<double>::infinity());
        };
        auto top_sum = [&](std::vector<double> values, int count) {
            std::sort(values.begin(), values.end(), std::greater<double>());
            double total = 0;
            for (int i = 0; i < count; ++i)
                total += values[i];
            return upwards(total);
        };
        auto covered = [&](const Yield &y) {
            return std::any_of(pool.begin(), pool.end(), [&](const Candidate &c) {
                return c.yield.cp >= y.cp && c.yield.pt >= y.pt && c.yield.shop >= y.shop;
            });
        };
        std::vector<std::pair<int, double>> reward_thresholds;
        if (!fixed_rank)
            for (const auto &row : rank_rows->items())
                reward_thresholds.emplace_back(int_field(row, "rank"),
                                               num_field(row, "required_score"));
        auto reward_covered = [&](double pt, double drop, double upper_score) {
            if (pool.empty())
                return false;
            if (fixed_rank)
                return covered(reward_models[rank - 2].calculate(pt, drop));
            upper_score = std::min(upper_score, stats.score_ceiling);
            if (mean_rewards) {
                Yield envelope;
                for (const auto &[thr_rank, threshold] : reward_thresholds) {
                    if (threshold > upper_score)
                        continue;
                    const Yield y = reward_models[thr_rank - 2].calculate(pt, drop);
                    envelope.cp = std::max(envelope.cp, y.cp);
                    envelope.pt = std::max(envelope.pt, y.pt);
                    envelope.shop = std::max(envelope.shop, y.shop);
                }
                if (finite_random_cp) {
                    const bool pruned = finite_envelope_covered(envelope);
                    if (pruned)
                        ++stats.cp_distribution_pruned_branches;
                    return pruned;
                }
                return covered(envelope);
            }
            for (const auto &[thr_rank, threshold] : reward_thresholds)
                if (threshold <= upper_score &&
                    !covered(reward_models[thr_rank - 2].calculate(pt, drop)))
                    return false;
            return true;
        };
        if (engine.members().size() * engine.snapshots().size() > 64 && !expired()) {
            RankOptions seed_options = options;
            seed_options.method = "fast";
            seed_options.verbose = false;
            seed_options.progress = {};
            PhaseSearchStats seed_stats;
            bool seed_complete = false;
            pool = search(engine, seed_options, phase, std::min(0.5, seconds * 0.1), seed_complete,
                          seed_stats);
            stats.seed_formations = seed_stats.complete_formations;
            const auto seeds = pool;
            const bool distinct_snapshots = engine.problem().constraints.distinct_snapshots;
            const auto &required_snapshots = engine.problem().constraints.required_snapshots;
            for (const auto &candidate : seeds) {
                double pt = 0, drop = 0;
                std::set<int64_t> used_snapshots;
                for (const auto &slot : candidate.formation.slots) {
                    pt += member_bonuses.at(slot.member).pt + snapshot_bonuses.at(slot.snapshot).pt;
                    drop += member_bonuses.at(slot.member).drop +
                            snapshot_bonuses.at(slot.snapshot).drop;
                    used_snapshots.insert(slot.snapshot);
                }
                for (size_t slot = 0; slot < candidate.formation.slots.size(); ++slot) {
                    const int64_t before_id = candidate.formation.slots[slot].snapshot;
                    const auto &before = snapshot_bonuses.at(before_id);
                    for (const Snapshot *snap : engine.snapshots()) {
                        if (expired())
                            break;
                        const auto &after = snapshot_bonuses.at(snap->id);
                        if (after.pt < before.pt || after.drop < before.drop ||
                            (after.pt == before.pt && after.drop == before.drop))
                            continue;
                        if (distinct_snapshots && snap->id != before_id &&
                            used_snapshots.count(snap->id))
                            continue;
                        if (std::find(required_snapshots.begin(), required_snapshots.end(),
                                      before_id) != required_snapshots.end() &&
                            std::find(required_snapshots.begin(), required_snapshots.end(),
                                      snap->id) == required_snapshots.end())
                            continue;
                        Formation f = candidate.formation;
                        f.slots[slot].snapshot = snap->id;
                        retain(f, pt - before.pt + after.pt, drop - before.drop + after.drop);
                    }
                }
            }
        }
        std::vector<double> member_pt, member_drop, all_snapshot_pt, all_snapshot_drop;
        for (const Member *m : engine.members()) {
            member_pt.push_back(member_bonuses.at(m->id).pt);
            member_drop.push_back(member_bonuses.at(m->id).drop);
        }
        for (const Snapshot *snap : engine.snapshots()) {
            all_snapshot_pt.push_back(snapshot_bonuses.at(snap->id).pt);
            all_snapshot_drop.push_back(snapshot_bonuses.at(snap->id).drop);
        }
        auto global_bonus = [&](const std::vector<double> &members,
                                const std::vector<double> &snapshots) {
            const double snap =
                engine.problem().constraints.distinct_snapshots
                    ? top_sum(snapshots, engine.team_size())
                    : upwards(*std::max_element(snapshots.begin(), snapshots.end()) *
                              engine.team_size());
            return upwards(top_sum(members, engine.team_size()) + snap);
        };
        if (reward_covered(global_bonus(member_pt, all_snapshot_pt),
                           global_bonus(member_drop, all_snapshot_drop),
                           std::numeric_limits<double>::infinity())) {
            stats.reward_ceiling_certified = true;
            complete = true;
            finalize();
            return pool;
        }
        if (score_bound.enabled && engine.team_size() <= 8 && !expired()) {
            RankOptions bound_options = options;
            bound_options.method = "exact";
            bound_options.objective = "theoretical_score";
            bound_options.top = 1;
            bound_options.restarts = 0;
            bound_options.anneal_steps = 0;
            bound_options.beam_width = std::min(16, options.beam_width);
            bound_options.verbose = false;
            bound_options.progress = {};
            bound_options.excluded_member_sets.clear();
            bound_options.initial_formations.clear();
            for (const auto &candidate : pool)
                bound_options.initial_formations.push_back(candidate.formation);
            bound_options.time_limit_s = std::min(0.5, seconds * 0.1);
            const auto ceiling = rank_formations(engine, bound_options);
            if (!ceiling.results.empty() && ceiling.audit.at("theoretical_max_certified").as_bool())
                stats.score_ceiling = *ceiling.results[0].ranking_score;
        }
        std::vector<double> snapshot_pt, snapshot_drop;
        for (const Snapshot *snap : engine.snapshots()) {
            snapshot_pt.push_back(snapshot_bonuses.at(snap->id).pt);
            snapshot_drop.push_back(snapshot_bonuses.at(snap->id).drop);
        }
        auto maximum_snapshot_sum = [&](const std::vector<double> &values) {
            return engine.problem().constraints.distinct_snapshots
                       ? top_sum(values, engine.team_size())
                       : upwards(*std::max_element(values.begin(), values.end()) *
                                 engine.team_size());
        };
        const double max_pt = maximum_snapshot_sum(snapshot_pt),
                     max_drop = maximum_snapshot_sum(snapshot_drop);
        std::vector<std::vector<double>> member_gains;
        if (score_bound.enabled) {
            member_gains.assign(engine.members().size(), std::vector<double>(engine.team_size()));
            for (size_t m = 0; m < engine.members().size(); ++m)
                for (size_t snap = 0; snap < engine.snapshots().size(); ++snap)
                    for (int k = 0; k < engine.team_size(); ++k)
                        member_gains[m][k] =
                            std::max(member_gains[m][k],
                                     score_bound.gains[m * engine.snapshots().size() + snap][k]);
        }
        std::vector<std::vector<double>> max_power;
        if (score_bound.enabled) {
            max_power.assign(leaders.size(), std::vector<double>(engine.members().size()));
            for (size_t l = 0; l < leaders.size(); ++l) {
                const auto &matrix = engine.power_matrix(engine.member_pos(leaders[l]->id));
                for (size_t m = 0; m < engine.members().size(); ++m)
                    max_power[l][m] = *std::max_element(matrix[m].begin(), matrix[m].end());
            }
        }
        auto descending = [&](const auto &value) {
            std::vector<size_t> order(snapshot_count);
            for (size_t snap = 0; snap < snapshot_count; ++snap)
                order[snap] = snap;
            std::stable_sort(order.begin(), order.end(),
                             [&](size_t lhs, size_t rhs) { return value(lhs) > value(rhs); });
            return order;
        };
        const auto pt_order = descending([&](size_t snap) { return snapshot_pt[snap]; });
        const auto drop_order = descending([&](size_t snap) { return snapshot_drop[snap]; });
        std::vector<std::vector<std::vector<size_t>>> gain_order;
        if (score_bound.enabled) {
            gain_order.resize(engine.members().size());
            for (size_t m = 0; m < engine.members().size(); ++m)
                for (int k = 0; k < engine.team_size(); ++k)
                    gain_order[m].push_back(descending([&](size_t snap) {
                        return score_bound.gains[m * snapshot_count + snap][k];
                    }));
        }
        const bool distinct_snapshots = engine.problem().constraints.distinct_snapshots;
        std::vector<size_t> required_positions;
        std::vector<char> is_required_snap(snapshot_count, 0);
        bool unavailable_required_snapshot = false;
        for (int64_t id : required_snapshot_ids) {
            auto found = std::find_if(engine.snapshots().begin(), engine.snapshots().end(),
                                      [&](const Snapshot *snap) { return snap->id == id; });
            if (found == engine.snapshots().end())
                unavailable_required_snapshot = true;
            else {
                const size_t pos = static_cast<size_t>(found - engine.snapshots().begin());
                required_positions.push_back(pos);
                is_required_snap[pos] = 1;
            }
        }
        bool monotone_rewards = fixed_rank;
        if (!fixed_rank) {
            monotone_rewards = true;
            for (size_t r = 0; r + 1 < reward_models.size() && monotone_rewards; ++r) {
                const auto &lhs = reward_models[r];
                const auto &rhs = reward_models[r + 1];
                if (lhs.base_pt > rhs.base_pt || lhs.base_cp > rhs.base_cp) {
                    monotone_rewards = false;
                    break;
                }
                if (lhs.items.empty())
                    continue;
                if (lhs.items.size() != rhs.items.size()) {
                    monotone_rewards = false;
                    break;
                }
                auto a_items = lhs.items;
                auto b_items = rhs.items;
                auto item_cmp = [](const PhaseRewards::Item &x, const PhaseRewards::Item &y) {
                    return x.probability != y.probability ? x.probability < y.probability
                                                          : x.count < y.count;
                };
                std::sort(a_items.begin(), a_items.end(), item_cmp);
                std::sort(b_items.begin(), b_items.end(), item_cmp);
                for (size_t idx = 0; idx < a_items.size(); ++idx) {
                    if (a_items[idx].count > b_items[idx].count ||
                        a_items[idx].probability > b_items[idx].probability) {
                        monotone_rewards = false;
                        break;
                    }
                }
            }
        }
        const size_t team_sz = static_cast<size_t>(engine.team_size());
        const size_t class_keep_cap = distinct_snapshots ? team_sz : size_t{1};
        const auto &durations_grid = engine.durations();
        std::vector<std::vector<int>> snap_class_of(
            engine.members().size(), std::vector<int>(snapshot_count, 0));
        std::vector<size_t> num_snap_classes(engine.members().size(), 0);
        for (size_t m = 0; m < engine.members().size(); ++m) {
            std::map<std::tuple<int64_t, double, double>, int> class_ids;
            for (size_t s = 0; s < snapshot_count; ++s) {
                auto key = std::make_tuple(durations_grid[m][s], snapshot_pt[s], snapshot_drop[s]);
                auto [it, added] =
                    class_ids.try_emplace(key, static_cast<int>(num_snap_classes[m]));
                if (added)
                    ++num_snap_classes[m];
                snap_class_of[m][s] = it->second;
            }
        }
        const size_t mask_count = score_bound.enabled ? size_t{1} << engine.team_size() : 0;
        std::vector<std::vector<size_t>> trigger_masks(engine.team_size() + 1);
        for (size_t mask = 0; mask < mask_count; ++mask)
            trigger_masks[__builtin_popcount(static_cast<unsigned>(mask))].push_back(mask);
        std::vector<std::vector<double>> suffix_pt(engine.members().size() + 1),
            suffix_drop(engine.members().size() + 1);
        for (size_t first = 0; first <= engine.members().size(); ++first) {
            std::vector<double> pt_values, drop_values;
            for (size_t m = first; m < engine.members().size(); ++m) {
                const auto &bonus = member_bonuses.at(engine.members()[m]->id);
                pt_values.push_back(bonus.pt);
                drop_values.push_back(bonus.drop);
            }
            int limit = std::min(static_cast<int>(pt_values.size()), engine.team_size());
            for (int count = 0; count <= limit; ++count) {
                suffix_pt[first].push_back(top_sum(pt_values, count));
                suffix_drop[first].push_back(top_sum(drop_values, count));
            }
        }
        std::vector<std::vector<std::vector<double>>> suffix_power;
        std::vector<std::vector<double>> suffix_gain;
        if (score_bound.enabled) {
            suffix_power.resize(leaders.size());
            for (size_t l = 0; l < leaders.size(); ++l) {
                suffix_power[l].resize(engine.members().size() + 1);
                for (size_t first = 0; first <= engine.members().size(); ++first) {
                    std::vector<double> values;
                    for (size_t m = first; m < engine.members().size(); ++m)
                        values.push_back(max_power[l][m]);
                    int limit = std::min(static_cast<int>(values.size()), engine.team_size());
                    for (int count = 0; count <= limit; ++count)
                        suffix_power[l][first].push_back(top_sum(values, count));
                }
            }
            suffix_gain.resize(engine.members().size() + 1);
            for (size_t first = 0; first <= engine.members().size(); ++first) {
                std::vector<double> values;
                for (size_t m = first; m < engine.members().size(); ++m) {
                    double best = 0;
                    for (int k = 0; k < engine.team_size(); ++k)
                        best = std::max(best, member_gains[m][k]);
                    values.push_back(best);
                }
                int limit = std::min(static_cast<int>(values.size()), engine.team_size());
                for (int count = 0; count <= limit; ++count)
                    suffix_gain[first].push_back(top_sum(values, count));
            }
        }
        const auto &base_matrix = engine.base_power_matrix();
        std::vector<char> leader_is_formation(leaders.size(), 0);
        for (size_t l = 0; l < leaders.size(); ++l)
            leader_is_formation[l] =
                engine.rules().leader_has_formation_conditions(*leaders[l]) ? 1 : 0;
        const std::vector<Candidate> initial_pool = pool;
        const double fixed_score_ceiling = stats.score_ceiling;
        const bool fixed_score_bound_enabled = stats.score_bound_enabled;
        struct WorkerResult {
            std::vector<Candidate> w_pool;
            PhaseSearchStats w_stats;
            bool w_complete = true;
        };
        auto run_exact_worker = [&](const std::vector<size_t> &root_members,
                                    WorkerResult &res) {
            res.w_pool = initial_pool;
            res.w_stats.score_bound_enabled = fixed_score_bound_enabled;
            res.w_stats.score_ceiling = fixed_score_ceiling;
            res.w_complete = true;
            auto &w_pool = res.w_pool;
            auto &w_stats = res.w_stats;
            auto &w_complete = res.w_complete;
            auto w_covered = [&](const Yield &y) {
                return std::any_of(w_pool.begin(), w_pool.end(), [&](const Candidate &c) {
                    return c.yield.cp >= y.cp && c.yield.pt >= y.pt && c.yield.shop >= y.shop;
                });
            };
            auto w_reward_covered = [&](double pt, double drop, double upper_score) {
                if (w_pool.empty())
                    return false;
                if (fixed_rank)
                    return w_covered(reward_models[rank - 2].calculate(pt, drop));
                upper_score = std::min(upper_score, fixed_score_ceiling);
                if (mean_rewards) {
                    Yield envelope;
                    for (const auto &[thr_rank, threshold] : reward_thresholds) {
                        if (threshold > upper_score)
                            continue;
                        const Yield y = reward_models[thr_rank - 2].calculate(pt, drop);
                        envelope.cp = std::max(envelope.cp, y.cp);
                        envelope.pt = std::max(envelope.pt, y.pt);
                        envelope.shop = std::max(envelope.shop, y.shop);
                    }
                    if (finite_random_cp) {
                        const bool pruned = finite_envelope_covered_in(w_pool, envelope);
                        if (pruned)
                            ++w_stats.cp_distribution_pruned_branches;
                        return pruned;
                    }
                    return w_covered(envelope);
                }
                for (const auto &[thr_rank, threshold] : reward_thresholds)
                    if (threshold <= upper_score &&
                        !w_covered(reward_models[thr_rank - 2].calculate(pt, drop)))
                        return false;
                return true;
            };
            std::vector<unsigned> snapshot_uses(snapshot_count, 0);
            std::vector<std::vector<double>> selected_dp(
                engine.team_size() + 1,
                std::vector<double>(mask_count, -std::numeric_limits<double>::infinity()));
            if (score_bound.enabled)
                selected_dp[0][0] = 0;
            std::vector<size_t> selected_snapshots(team_sz, 0);
            std::vector<double> group_pt(team_sz + 1, 0.0), group_drop(team_sz + 1, 0.0);
            std::vector<double> work_dp(mask_count), next_dp(mask_count);
            std::vector<std::vector<double>> future_gain_buf(
                team_sz, std::vector<double>(team_sz, 0.0));
            std::vector<std::vector<double>> cond_rows_buf(
                team_sz, std::vector<double>(team_sz, 0.0));
            std::vector<std::vector<int64_t>> exact_power(
                team_sz, std::vector<int64_t>(snapshot_count, 0));
            std::vector<std::vector<size_t>> allowed_snaps(team_sz);
            std::vector<std::vector<size_t>> class_top_buf;
            std::vector<size_t> scoped_members;
            scoped_members.reserve(team_sz);
            Formation formation;
            double group_gain_upper = 0;
            auto first_available = [&](const std::vector<size_t> &order) {
                for (size_t snap : order)
                    if (!distinct_snapshots || !snapshot_uses[snap])
                        return snap;
                return snapshot_count;
            };
            auto snapshot_bonus = [&](const std::vector<size_t> &order,
                                      const std::vector<double> &values, size_t remaining) {
                if (!remaining)
                    return 0.0;
                if (!distinct_snapshots)
                    return upwards(values[order.front()] * remaining);
                double sum = 0;
                for (size_t snap : order)
                    if (!snapshot_uses[snap]) {
                        sum += values[snap];
                        if (!--remaining)
                            break;
                    }
                return upwards(sum);
            };
            auto cached_prunable = [&](size_t depth, double pt, double drop,
                                       double selected_power) {
                ++w_stats.bound_nodes;
                ++w_stats.cached_snapshot_nodes;
                const size_t remaining = team_sz - depth;
                const size_t missing_required =
                    std::count_if(required_positions.begin(), required_positions.end(),
                                  [&](size_t snap) { return !snapshot_uses[snap]; });
                if (unavailable_required_snapshot || missing_required > remaining ||
                    (distinct_snapshots && snapshot_count - depth < remaining)) {
                    ++w_stats.infeasible_branches;
                    return true;
                }
                const double upper_pt =
                    upwards(pt + group_pt[depth] + snapshot_bonus(pt_order, snapshot_pt, remaining));
                const double upper_drop = upwards(
                    drop + group_drop[depth] + snapshot_bonus(drop_order, snapshot_drop, remaining));
                auto covered_score = [&](double score) {
                    if (!w_reward_covered(upper_pt, upper_drop, score))
                        return false;
                    ++w_stats.reward_pruned_branches;
                    return true;
                };
                if (covered_score(fixed_score_ceiling))
                    return true;
                if (!score_bound.enabled)
                    return false;
                double power = selected_power;
                for (size_t i = depth; i < scoped_members.size(); ++i) {
                    bool found_snap = false;
                    for (size_t snap : allowed_snaps[i]) {
                        if (!distinct_snapshots || !snapshot_uses[snap]) {
                            power += static_cast<double>(exact_power[i][snap]);
                            found_snap = true;
                            break;
                        }
                    }
                    if (!found_snap) {
                        ++w_stats.infeasible_branches;
                        return true;
                    }
                }
                const double upper_power = upwards(power);
                auto score_upper = [&](double gain) {
                    return NativeScoreBound::upper(upper_power, upwards(gain), score_bound.base,
                                                   score_bound.max_power, engine.team_size(),
                                                   engine.chart().times.size());
                };
                if (covered_score(score_upper(group_gain_upper)))
                    return true;
                auto &dp = selected_dp[depth];
                std::fill(dp.begin(), dp.end(), -std::numeric_limits<double>::infinity());
                const auto &last_gain =
                    score_bound.gains[scoped_members[depth - 1] * snapshot_count +
                                      selected_snapshots[depth - 1]];
                for (size_t mask : trigger_masks[depth - 1])
                    for (int k = 0; k < engine.team_size(); ++k)
                        if (!(mask & (size_t{1} << k)))
                            dp[mask | (size_t{1} << k)] =
                                std::max(dp[mask | (size_t{1} << k)],
                                         selected_dp[depth - 1][mask] + last_gain[k]);
                auto completion_gain = [&](const std::vector<std::vector<double>> &rows,
                                           size_t row_count) {
                    std::copy(dp.begin(), dp.end(), work_dp.begin());
                    for (size_t i = 0; i < row_count; ++i) {
                        std::fill(next_dp.begin(), next_dp.end(),
                                  -std::numeric_limits<double>::infinity());
                        for (size_t mask : trigger_masks[depth + i])
                            for (int k = 0; k < engine.team_size(); ++k)
                                if (!(mask & (size_t{1} << k)))
                                    next_dp[mask | (size_t{1} << k)] =
                                        std::max(next_dp[mask | (size_t{1} << k)],
                                                 work_dp[mask] + rows[i][k]);
                        work_dp.swap(next_dp);
                    }
                    return work_dp.back();
                };
                for (size_t i = depth; i < scoped_members.size(); ++i) {
                    const size_t m = scoped_members[i];
                    for (int k = 0; k < engine.team_size(); ++k) {
                        const size_t snap = first_available(gain_order[m][k]);
                        future_gain_buf[i - depth][k] =
                            score_bound.gains[m * snapshot_count + snap][k];
                    }
                }
                const double upper_score = score_upper(completion_gain(future_gain_buf, remaining));
                if (covered_score(upper_score))
                    return true;
                if (mean_rewards)
                    return false;
                if (remaining < 2 || depth > 2)
                    return false;
                ++w_stats.coupled_bound_nodes;
                auto axis_value = [](const Yield &y, int axis) {
                    return axis == 0 ? y.cp : axis == 1 ? y.pt : y.shop;
                };
                for (const auto &[thr_rank, threshold] : reward_thresholds) {
                    if (threshold > std::min(upper_score, fixed_score_ceiling))
                        continue;
                    const auto &model = reward_models[thr_rank - 2];
                    const Yield upper_yield = model.calculate(upper_pt, upper_drop);
                    if (w_covered(upper_yield))
                        continue;
                    bool rank_covered = false;
                    for (const auto &witness : w_pool) {
                        bool can_escape = false;
                        for (int axis = 0; axis < 3 && !can_escape; ++axis) {
                            if (axis_value(upper_yield, axis) <= axis_value(witness.yield, axis))
                                continue;
                            double conditional_power = selected_power;
                            for (size_t r = 0; r < remaining; ++r)
                                std::fill(cond_rows_buf[r].begin(), cond_rows_buf[r].end(), 0.0);
                            bool feasible = true;
                            const double other_pt =
                                snapshot_bonus(pt_order, snapshot_pt, remaining - 1);
                            const double other_drop =
                                snapshot_bonus(drop_order, snapshot_drop, remaining - 1);
                            for (size_t i = depth; i < scoped_members.size(); ++i) {
                                const size_t m = scoped_members[i];
                                double best_power = -1;
                                for (size_t snap : allowed_snaps[i]) {
                                    if (distinct_snapshots && snapshot_uses[snap])
                                        continue;
                                    const Yield edge_yield = model.calculate(
                                        upwards(pt + group_pt[depth] + snapshot_pt[snap] +
                                                other_pt),
                                        upwards(drop + group_drop[depth] + snapshot_drop[snap] +
                                                other_drop));
                                    if (axis_value(edge_yield, axis) <=
                                        axis_value(witness.yield, axis))
                                        continue;
                                    best_power = std::max(
                                        best_power, static_cast<double>(exact_power[i][snap]));
                                    for (int k = 0; k < engine.team_size(); ++k)
                                        cond_rows_buf[i - depth][k] =
                                            std::max(cond_rows_buf[i - depth][k],
                                                     score_bound.gains[m * snapshot_count + snap]
                                                                      [k]);
                                }
                                if (best_power < 0) {
                                    feasible = false;
                                    break;
                                }
                                conditional_power += best_power;
                            }
                            if (feasible &&
                                NativeScoreBound::upper(
                                    upwards(conditional_power),
                                    upwards(completion_gain(cond_rows_buf, remaining)),
                                    score_bound.base, score_bound.max_power, engine.team_size(),
                                    engine.chart().times.size()) >= threshold)
                                can_escape = true;
                        }
                        if (!can_escape) {
                            rank_covered = true;
                            break;
                        }
                    }
                    if (!rank_covered)
                        return false;
                }
                ++w_stats.coupled_pruned_branches;
                ++w_stats.reward_pruned_branches;
                return true;
            };
            std::function<void(size_t, double, double, double)> snapshots;
            snapshots = [&](size_t depth, double pt, double drop, double power) {
                if (expired()) {
                    w_complete = false;
                    return;
                }
                if (depth && cached_prunable(depth, pt, drop, power))
                    return;
                if (depth == scoped_members.size()) {
                    retain_into(w_pool, w_stats, w_complete, formation, pt, drop,
                                score_bound.enabled ? power : -1.0);
                    return;
                }
                const size_t m = scoped_members[depth];
                for (size_t snap : allowed_snaps[depth]) {
                    if (distinct_snapshots && snapshot_uses[snap])
                        continue;
                    const auto &mb = member_bonuses.at(engine.members()[m]->id);
                    const auto &sb = snapshot_bonuses.at(engine.snapshots()[snap]->id);
                    formation.slots.push_back(Slot{engine.members()[m]->id,
                                                   engine.snapshots()[snap]->id,
                                                   static_cast<int>(depth) + 1});
                    selected_snapshots[depth] = snap;
                    ++snapshot_uses[snap];
                    snapshots(depth + 1, pt + mb.pt + sb.pt, drop + mb.drop + sb.drop,
                              score_bound.enabled ? power + static_cast<double>(exact_power[depth][snap])
                                                  : 0.0);
                    --snapshot_uses[snap];
                    formation.slots.pop_back();
                    if (!w_complete)
                        return;
                }
            };
            auto build_allowed_snaps = [&](size_t leader_idx,
                                           const std::vector<const Member *> &team) {
                const bool has_cond = leader_is_formation[leader_idx] != 0;
                const int leader_pos = engine.member_pos(leaders[leader_idx]->id);
                const PowerMatrix *leader_matrix =
                    (!has_cond && score_bound.enabled) ? &engine.power_matrix(leader_pos) : nullptr;
                for (size_t row = 0; row < team_sz; ++row) {
                    const size_t m = scoped_members[row];
                    const int64_t leader_delta =
                        (has_cond && score_bound.enabled)
                            ? engine.leader_power_delta(static_cast<size_t>(leader_pos), m, &team)
                            : 0;
                    for (size_t s = 0; s < snapshot_count; ++s) {
                        exact_power[row][s] =
                            score_bound.enabled
                                ? (has_cond ? base_matrix[m][s] + leader_delta
                                            : (*leader_matrix)[m][s])
                                : 0;
                    }
                    auto &allowed = allowed_snaps[row];
                    allowed.clear();
                    if (!monotone_rewards) {
                        allowed.reserve(snapshot_count);
                        for (size_t s = 0; s < snapshot_count; ++s)
                            allowed.push_back(s);
                    } else {
                        const size_t nc = num_snap_classes[m];
                        if (class_top_buf.size() < nc)
                            class_top_buf.resize(nc);
                        for (size_t c = 0; c < nc; ++c)
                            class_top_buf[c].clear();
                        for (size_t s = 0; s < snapshot_count; ++s) {
                            if (is_required_snap[s]) {
                                allowed.push_back(s);
                                continue;
                            }
                            auto &bucket = class_top_buf[static_cast<size_t>(snap_class_of[m][s])];
                            const int64_t p = exact_power[row][s];
                            size_t pos = bucket.size();
                            while (pos > 0 && exact_power[row][bucket[pos - 1]] < p)
                                --pos;
                            if (pos < class_keep_cap) {
                                bucket.insert(bucket.begin() + static_cast<ptrdiff_t>(pos), s);
                                if (bucket.size() > class_keep_cap)
                                    bucket.pop_back();
                            }
                        }
                        for (size_t c = 0; c < nc; ++c)
                            allowed.insert(allowed.end(), class_top_buf[c].begin(),
                                           class_top_buf[c].end());
                    }
                    if (score_bound.enabled) {
                        std::stable_sort(allowed.begin(), allowed.end(),
                                         [&](size_t lhs, size_t rhs) {
                                             return exact_power[row][lhs] > exact_power[row][rhs];
                                         });
                    }
                }
            };
            std::function<void(size_t, double, double)> groups;
            groups = [&](size_t first, double pt, double drop) {
                if (expired()) {
                    w_complete = false;
                    return;
                }
                const size_t remaining = team_sz - scoped_members.size();
                if (remaining >= suffix_pt[first].size())
                    return;
                double upper_score = fixed_score_ceiling;
                if (remaining && score_bound.enabled) {
                    double prefix_gain = suffix_gain[first][remaining];
                    for (size_t m : scoped_members) {
                        double best = 0;
                        for (int k = 0; k < engine.team_size(); ++k)
                            best = std::max(best, member_gains[m][k]);
                        prefix_gain += best;
                    }
                    double power_upper = 0;
                    for (size_t l = 0; l < leaders.size(); ++l) {
                        double p = suffix_power[l][first][remaining];
                        for (size_t m : scoped_members)
                            p += max_power[l][m];
                        power_upper = std::max(power_upper, p);
                    }
                    upper_score = std::min(
                        upper_score,
                        NativeScoreBound::upper(upwards(power_upper), upwards(prefix_gain),
                                                score_bound.base, score_bound.max_power,
                                                engine.team_size(), engine.chart().times.size()));
                }
                if (remaining &&
                    w_reward_covered(upwards(pt + suffix_pt[first][remaining] + max_pt),
                                     upwards(drop + suffix_drop[first][remaining] + max_drop),
                                     upper_score)) {
                    ++w_stats.pruned_member_prefixes;
                    return;
                }
                if (scoped_members.size() == team_sz) {
                    ++w_stats.member_groups;
                    for (int64_t required : required_member_ids)
                        if (std::none_of(scoped_members.begin(), scoped_members.end(),
                                         [&](size_t m) {
                                             return engine.members()[m]->id == required;
                                         }))
                            return;
                    std::vector<size_t> eligible_leaders;
                    for (size_t l = 0; l < leaders.size(); ++l)
                        if (std::any_of(scoped_members.begin(), scoped_members.end(), [&](size_t m) {
                                return engine.members()[m]->id == leaders[l]->id;
                            }))
                            eligible_leaders.push_back(l);
                    if (eligible_leaders.empty())
                        return;
                    double upper_pt = upwards(pt + max_pt), upper_drop = upwards(drop + max_drop);
                    if (w_reward_covered(upper_pt, upper_drop, fixed_score_ceiling)) {
                        ++w_stats.bounded_member_groups;
                        return;
                    }
                    if (score_bound.enabled) {
                        std::vector<double> dp(mask_count,
                                               -std::numeric_limits<double>::infinity());
                        dp[0] = 0;
                        for (size_t mask = 0; mask + 1 < dp.size(); ++mask) {
                            size_t m =
                                scoped_members[__builtin_popcount(static_cast<unsigned>(mask))];
                            for (int k = 0; k < engine.team_size(); ++k)
                                if (!(mask & (size_t{1} << k)))
                                    dp[mask | (size_t{1} << k)] = std::max(
                                        dp[mask | (size_t{1} << k)], dp[mask] + member_gains[m][k]);
                        }
                        group_gain_upper = dp.back();
                    }
                    std::vector<const Member *> team;
                    team.reserve(team_sz);
                    for (size_t m : scoped_members)
                        team.push_back(engine.members()[m]);
                    group_pt.back() = group_drop.back() = 0;
                    for (size_t i = scoped_members.size(); i-- > 0;) {
                        const auto &bonus =
                            member_bonuses.at(engine.members()[scoped_members[i]]->id);
                        group_pt[i] = group_pt[i + 1] + bonus.pt;
                        group_drop[i] = group_drop[i + 1] + bonus.drop;
                    }
                    for (size_t l : eligible_leaders) {
                        if (score_bound.enabled) {
                            double exact_team_ub = 0;
                            const bool has_cond = leader_is_formation[l] != 0;
                            const int leader_pos = engine.member_pos(leaders[l]->id);
                            if (has_cond) {
                                for (size_t m : scoped_members) {
                                    const int64_t delta = engine.leader_power_delta(
                                        static_cast<size_t>(leader_pos), m, &team);
                                    const int64_t base_max = *std::max_element(
                                        base_matrix[m].begin(), base_matrix[m].end());
                                    exact_team_ub += static_cast<double>(base_max + delta);
                                }
                            } else {
                                for (size_t m : scoped_members)
                                    exact_team_ub += max_power[l][m];
                            }
                            const double score = NativeScoreBound::upper(
                                upwards(exact_team_ub), upwards(group_gain_upper), score_bound.base,
                                score_bound.max_power, engine.team_size(),
                                engine.chart().times.size());
                            if (w_reward_covered(upper_pt, upper_drop, score)) {
                                ++w_stats.bounded_member_groups;
                                continue;
                            }
                        }
                        formation.leader = leaders[l]->id;
                        build_allowed_snaps(l, team);
                        snapshots(0, 0, 0, 0);
                        if (!w_complete)
                            return;
                    }
                    return;
                }
                for (size_t m = first; m < engine.members().size(); ++m) {
                    bool legal = true;
                    if (engine.problem().constraints.distinct_characters)
                        for (size_t selected : scoped_members)
                            legal = legal && engine.members()[selected]->character !=
                                                 engine.members()[m]->character;
                    if (!legal)
                        continue;
                    const auto &bonus = member_bonuses.at(engine.members()[m]->id);
                    scoped_members.push_back(m);
                    groups(m + 1, pt + bonus.pt, drop + bonus.drop);
                    scoped_members.pop_back();
                    if (!w_complete)
                        return;
                }
            };
            for (size_t root_m : root_members) {
                if (expired()) {
                    w_complete = false;
                    return;
                }
                const auto &bonus = member_bonuses.at(engine.members()[root_m]->id);
                scoped_members.clear();
                scoped_members.push_back(root_m);
                groups(root_m + 1, bonus.pt, bonus.drop);
                if (!w_complete)
                    return;
            }
        };
        const size_t total_members = engine.members().size();
        const unsigned int hw = std::thread::hardware_concurrency();
        const size_t num_workers = (total_members >= 12 && !expired())
                                       ? std::min<size_t>(total_members,
                                                          std::min<size_t>(8, std::max(1u, hw)))
                                       : size_t{1};
        if (num_workers <= 1) {
            std::vector<size_t> all_roots(total_members);
            for (size_t m = 0; m < total_members; ++m)
                all_roots[m] = m;
            WorkerResult res;
            run_exact_worker(all_roots, res);
            pool = std::move(res.w_pool);
            complete = complete && res.w_complete;
            stats.complete_formations += res.w_stats.complete_formations;
            stats.index_evaluations += res.w_stats.index_evaluations;
            stats.absolute_score_evaluations += res.w_stats.absolute_score_evaluations;
            stats.dominated_before_evaluation += res.w_stats.dominated_before_evaluation;
            stats.bound_nodes += res.w_stats.bound_nodes;
            stats.reward_pruned_branches += res.w_stats.reward_pruned_branches;
            stats.infeasible_branches += res.w_stats.infeasible_branches;
            stats.cached_snapshot_nodes += res.w_stats.cached_snapshot_nodes;
            stats.member_groups += res.w_stats.member_groups;
            stats.bounded_member_groups += res.w_stats.bounded_member_groups;
            stats.pruned_member_prefixes += res.w_stats.pruned_member_prefixes;
            stats.coupled_bound_nodes += res.w_stats.coupled_bound_nodes;
            stats.coupled_pruned_branches += res.w_stats.coupled_pruned_branches;
            stats.cp_distribution_pruned_candidates +=
                res.w_stats.cp_distribution_pruned_candidates;
            stats.cp_distribution_pruned_branches += res.w_stats.cp_distribution_pruned_branches;
        } else {
            engine.base_power_matrix();
            engine.durations();
            engine.boosts();
            engine.gains();
            engine.member_perfect_only();
            for (const Member *ldr : leaders)
                engine.power_matrix(static_cast<size_t>(engine.member_pos(ldr->id)));
            std::vector<WorkerResult> worker_results(num_workers);
            std::atomic<size_t> next_root(0);
            std::exception_ptr worker_exception;
            std::mutex exception_mtx;
            auto worker_fn = [&](size_t w) {
                try {
                    WorkerResult &res = worker_results[w];
                    res.w_pool = initial_pool;
                    res.w_stats.score_bound_enabled = fixed_score_bound_enabled;
                    res.w_stats.score_ceiling = fixed_score_ceiling;
                    while (true) {
                        const size_t root_m = next_root.fetch_add(1, std::memory_order_relaxed);
                        if (root_m >= total_members)
                            break;
                        WorkerResult single;
                        run_exact_worker({root_m}, single);
                        // Merge this root's frontier into worker's pool so subsequent roots tighten.
                        for (auto &c : single.w_pool) {
                            auto covers = [&](const Candidate &lhs, const Candidate &rhs) {
                                return dominates(lhs.yield, rhs.yield) &&
                                       (!finite_random_cp || cp_dominates(lhs, rhs));
                            };
                            bool dom = false;
                            for (const auto &other : res.w_pool)
                                if (covers(other, c)) {
                                    dom = true;
                                    break;
                                }
                            if (dom)
                                continue;
                            res.w_pool.erase(std::remove_if(res.w_pool.begin(), res.w_pool.end(),
                                                            [&](const Candidate &o) {
                                                                return covers(c, o);
                                                            }),
                                             res.w_pool.end());
                            auto eq = std::find_if(res.w_pool.begin(), res.w_pool.end(),
                                                   [&](const Candidate &o) {
                                                       return (!finite_random_cp ||
                                                               o.cp_distribution ==
                                                                   c.cp_distribution) &&
                                                              o.yield.cp == c.yield.cp &&
                                                              o.yield.pt == c.yield.pt &&
                                                              o.yield.shop == c.yield.shop;
                                                   });
                            if (eq == res.w_pool.end())
                                res.w_pool.push_back(std::move(c));
                            else if (c.score.index > eq->score.index)
                                *eq = std::move(c);
                        }
                        res.w_complete = res.w_complete && single.w_complete;
                        res.w_stats.complete_formations += single.w_stats.complete_formations;
                        res.w_stats.index_evaluations += single.w_stats.index_evaluations;
                        res.w_stats.absolute_score_evaluations +=
                            single.w_stats.absolute_score_evaluations;
                        res.w_stats.dominated_before_evaluation +=
                            single.w_stats.dominated_before_evaluation;
                        res.w_stats.bound_nodes += single.w_stats.bound_nodes;
                        res.w_stats.reward_pruned_branches += single.w_stats.reward_pruned_branches;
                        res.w_stats.infeasible_branches += single.w_stats.infeasible_branches;
                        res.w_stats.cached_snapshot_nodes += single.w_stats.cached_snapshot_nodes;
                        res.w_stats.member_groups += single.w_stats.member_groups;
                        res.w_stats.bounded_member_groups += single.w_stats.bounded_member_groups;
                        res.w_stats.pruned_member_prefixes += single.w_stats.pruned_member_prefixes;
                        res.w_stats.coupled_bound_nodes += single.w_stats.coupled_bound_nodes;
                        res.w_stats.coupled_pruned_branches +=
                            single.w_stats.coupled_pruned_branches;
                        res.w_stats.cp_distribution_pruned_candidates +=
                            single.w_stats.cp_distribution_pruned_candidates;
                        res.w_stats.cp_distribution_pruned_branches +=
                            single.w_stats.cp_distribution_pruned_branches;
                        if (!res.w_complete)
                            break;
                    }
                } catch (...) {
                    std::lock_guard<std::mutex> lock(exception_mtx);
                    if (!worker_exception)
                        worker_exception = std::current_exception();
                }
            };
            std::vector<std::thread> threads;
            threads.reserve(num_workers - 1);
            for (size_t w = 1; w < num_workers; ++w)
                threads.emplace_back(worker_fn, w);
            worker_fn(0);
            for (auto &t : threads)
                t.join();
            if (worker_exception)
                std::rethrow_exception(worker_exception);
            std::vector<Candidate> all_candidates = initial_pool;
            for (auto &res : worker_results) {
                complete = complete && res.w_complete;
                stats.complete_formations += res.w_stats.complete_formations;
                stats.index_evaluations += res.w_stats.index_evaluations;
                stats.absolute_score_evaluations += res.w_stats.absolute_score_evaluations;
                stats.dominated_before_evaluation += res.w_stats.dominated_before_evaluation;
                stats.bound_nodes += res.w_stats.bound_nodes;
                stats.reward_pruned_branches += res.w_stats.reward_pruned_branches;
                stats.infeasible_branches += res.w_stats.infeasible_branches;
                stats.cached_snapshot_nodes += res.w_stats.cached_snapshot_nodes;
                stats.member_groups += res.w_stats.member_groups;
                stats.bounded_member_groups += res.w_stats.bounded_member_groups;
                stats.pruned_member_prefixes += res.w_stats.pruned_member_prefixes;
                stats.coupled_bound_nodes += res.w_stats.coupled_bound_nodes;
                stats.coupled_pruned_branches += res.w_stats.coupled_pruned_branches;
                stats.cp_distribution_pruned_candidates +=
                    res.w_stats.cp_distribution_pruned_candidates;
                stats.cp_distribution_pruned_branches +=
                    res.w_stats.cp_distribution_pruned_branches;
                for (auto &c : res.w_pool)
                    all_candidates.push_back(std::move(c));
            }
            // Deterministic merge order independent of thread scheduling.
            std::stable_sort(all_candidates.begin(), all_candidates.end(),
                             [&](const Candidate &lhs, const Candidate &rhs) {
                                 if (lhs.yield.pt != rhs.yield.pt)
                                     return lhs.yield.pt > rhs.yield.pt;
                                 if (lhs.yield.shop != rhs.yield.shop)
                                     return lhs.yield.shop > rhs.yield.shop;
                                 if (lhs.yield.cp != rhs.yield.cp)
                                     return lhs.yield.cp > rhs.yield.cp;
                                 if (lhs.score.index != rhs.score.index)
                                     return lhs.score.index > rhs.score.index;
                                 return formation_key(lhs.formation) < formation_key(rhs.formation);
                             });
            pool.clear();
            auto covers = [&](const Candidate &lhs, const Candidate &rhs) {
                return dominates(lhs.yield, rhs.yield) &&
                       (!finite_random_cp || cp_dominates(lhs, rhs));
            };
            for (auto &c : all_candidates) {
                bool dom = false;
                for (const auto &other : pool)
                    if (covers(other, c)) {
                        dom = true;
                        break;
                    }
                if (dom)
                    continue;
                pool.erase(std::remove_if(pool.begin(), pool.end(),
                                          [&](const Candidate &o) { return covers(c, o); }),
                           pool.end());
                auto eq = std::find_if(pool.begin(), pool.end(), [&](const Candidate &o) {
                    return (!finite_random_cp || o.cp_distribution == c.cp_distribution) &&
                           o.yield.cp == c.yield.cp && o.yield.pt == c.yield.pt &&
                           o.yield.shop == c.yield.shop;
                });
                if (eq == pool.end())
                    pool.push_back(std::move(c));
                else if (c.score.index > eq->score.index)
                    *eq = std::move(c);
            }
        }
        finalize();
        return pool;
    }
    struct State {
        Formation f;
        double power = 0, base_power = 0, gain = 0, pt = 0, drop = 0;
        Yield y;
    };
    std::map<std::pair<int, std::vector<int>>, int64_t> leader_sum_cache;
    auto partial_leader_sum = [&](int leader_idx, const std::vector<Slot> &slots) -> int64_t {
        std::vector<int> member_indices;
        member_indices.reserve(slots.size());
        for (const auto &slot : slots)
            member_indices.push_back(engine.member_pos(slot.member));
        std::sort(member_indices.begin(), member_indices.end());
        auto key = std::make_pair(leader_idx, std::move(member_indices));
        auto it = leader_sum_cache.find(key);
        if (it != leader_sum_cache.end())
            return it->second;
        if (leader_sum_cache.size() >= 8192)
            leader_sum_cache.clear();
        std::vector<const Member *> team;
        team.reserve(key.second.size());
        for (int idx : key.second)
            team.push_back(engine.members()[static_cast<size_t>(idx)]);
        int64_t delta = 0;
        for (int idx : key.second)
            delta += engine.leader_power_delta(static_cast<size_t>(leader_idx),
                                               static_cast<size_t>(idx), &team);
        leader_sum_cache.emplace(std::move(key), delta);
        return delta;
    };
    auto metric = [](const State &s, int axis) {
        const double index = s.power * (1 + s.gain);
        switch (axis) {
        case 0:
            return s.y.cp;
        case 1:
            return s.y.pt;
        case 2:
            return s.y.shop;
        case 3:
            return index;
        case 4:
            return s.y.pt / 100 + s.y.shop / 120;
        case 5:
            return s.y.pt * s.y.shop;
        case 6:
            return index * (1 + s.pt / 10000);
        case 7:
            return index * (1 + s.drop / 10000);
        default:
            return index * (1 + s.pt / 10000) * (1 + s.drop / 10000);
        }
    };
    auto extend = [&](const State &state, const Member *m, const Snapshot *snap, State &n) {
        for (const auto &slot : state.f.slots) {
            const Member *used = engine.index().member_by_id.at(slot.member);
            if (slot.member == m->id ||
                (engine.problem().constraints.distinct_characters &&
                 used->character == m->character) ||
                (engine.problem().constraints.distinct_snapshots && slot.snapshot == snap->id))
                return false;
        }
        int missing_members = 0, missing_snapshots = 0;
        for (int64_t id : required_member_ids) {
            bool found = id == m->id;
            for (const auto &slot : state.f.slots)
                found = found || slot.member == id;
            missing_members += !found;
        }
        for (int64_t id : required_snapshot_ids) {
            bool found = id == snap->id;
            for (const auto &slot : state.f.slots)
                found = found || slot.snapshot == id;
            missing_snapshots += !found;
        }
        int remaining = engine.team_size() - static_cast<int>(state.f.slots.size()) - 1;
        if (missing_members > remaining || missing_snapshots > remaining)
            return false;
        n = state;
        n.f.slots.push_back(Slot{m->id, snap->id, static_cast<int>(n.f.slots.size()) + 1});
        int leader_idx = engine.member_pos(state.f.leader);
        int mi = engine.member_pos(m->id), si = engine.snapshot_pos(snap->id);
        if (engine.rules().leader_has_formation_conditions(
                *engine.members()[static_cast<size_t>(leader_idx)])) {
            n.base_power += engine.base_power_matrix()[static_cast<size_t>(mi)]
                                                      [static_cast<size_t>(si)];
            n.power = n.base_power + partial_leader_sum(leader_idx, n.f.slots);
        } else {
            n.power += engine.slot_power(static_cast<size_t>(leader_idx), static_cast<size_t>(mi),
                                         static_cast<size_t>(si));
        }
        const auto &gains = engine.gains()[mi][si];
        n.gain += *std::max_element(gains.begin(), gains.end());
        const auto &mb = member_bonuses.at(m->id);
        const auto &sb = snapshot_bonuses.at(snap->id);
        n.pt += mb.pt + sb.pt;
        n.drop += mb.drop + sb.drop;
        n.y = reward_model.calculate(n.pt, n.drop);
        return true;
    };
    auto retain_valid = [&](const State &state) {
        if (state.f.slots.size() != static_cast<size_t>(engine.team_size()))
            return;
        try {
            state.f.validate(engine.problem());
        } catch (const SpecError &) {
            return;
        }
        retain(state.f, state.pt, state.drop);
    };
    const bool seed_scope =
        engine.team_size() <= 8 && std::all_of(engine.members().begin(), engine.members().end(),
                                               [](const Member *m) { return m->character >= 0; });
    if (!fixed_rank && seed_scope && !expired()) {
        RankOptions seed_options = options;
        seed_options.method = "fast";
        seed_options.verbose = false;
        seed_options.progress = {};
        seed_options.objective = "index";
        seed_options.top = 4;
        seed_options.beam_width = std::min(16, options.beam_width);
        seed_options.restarts = 0;
        seed_options.anneal_steps = 0;
        seed_options.time_limit_s = std::min(0.25, seconds * 0.15);
        auto seeds = rank_formations(engine, seed_options);
        for (const auto &score : seeds.results) {
            if (expired())
                break;
            State state;
            state.f.leader = score.leader;
            for (const auto &slot : score.slots) {
                state.f.slots.push_back(Slot{slot.member, slot.snapshot, slot.trigger});
                state.pt +=
                    member_bonuses.at(slot.member).pt + snapshot_bonuses.at(slot.snapshot).pt;
                state.drop +=
                    member_bonuses.at(slot.member).drop + snapshot_bonuses.at(slot.snapshot).drop;
            }
            retain_valid(state);
            ++stats.score_seeds;
        }
    }
    for (int axis : {1, 2, 6, 3, 5, 7, 8}) {
        if (expired())
            break;
        for (const Member *leader : leaders) {
            if (expired())
                break;
            if (axis == 1)
                ++stats.leaders_seeded;
            State state;
            state.f.leader = leader->id;
            for (int depth = 0; depth < engine.team_size(); ++depth) {
                State best;
                double best_metric = -1, best_index = -1;
                for (const Member *m : engine.members()) {
                    if (depth == 0 && m->id != leader->id)
                        continue;
                    for (const Snapshot *snap : engine.snapshots()) {
                        State next;
                        if (!extend(state, m, snap, next))
                            continue;
                        double value = metric(next, axis), index = metric(next, 3);
                        if (value > best_metric || (value == best_metric && index > best_index)) {
                            best_metric = value;
                            best_index = index;
                            best = std::move(next);
                        }
                    }
                }
                if (best_metric < 0)
                    break;
                state = std::move(best);
            }
            retain_valid(state);
            if (expired())
                break;
        }
    }
    size_t leaders_remaining = leaders.size();
    for (const Member *leader : leaders) {
        if (expired())
            break;
        double remaining =
            seconds -
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        const auto leader_start = std::chrono::steady_clock::now();
        double leader_seconds = remaining / std::max(size_t{1}, leaders_remaining--);
        auto leader_expired = [&] {
            return expired() ||
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - leader_start)
                           .count() >= leader_seconds;
        };
        const int width = !std::isfinite(leader_seconds)
                              ? options.beam_width
                              : (leader_seconds < 0.05  ? 1
                                 : leader_seconds < 0.2 ? std::min(options.beam_width, 8)
                                 : leader_seconds < 1.0 ? std::min(options.beam_width, 32)
                                                        : options.beam_width);
        std::vector<State> beam;
        State anchor;
        anchor.f.leader = leader->id;
        for (const Snapshot *snap : engine.snapshots()) {
            State state;
            if (extend(anchor, leader, snap, state))
                beam.push_back(std::move(state));
        }
        for (int depth = 1; depth < engine.team_size() && !beam.empty(); ++depth) {
            std::vector<State> next;
            auto trim = [&]() {
                std::vector<State> selected;
                std::set<FormationKey> seen;
                std::vector<size_t> indices(next.size());
                for (size_t i = 0; i < indices.size(); ++i)
                    indices[i] = i;
                const size_t count = std::min(next.size(), static_cast<size_t>(width));
                for (int axis = 0; axis < 9; ++axis) {
                    std::partial_sort(indices.begin(), indices.begin() + count, indices.end(),
                                      [&](size_t l, size_t r) {
                                          double x = metric(next[l], axis),
                                                 y = metric(next[r], axis);
                                          if (x != y)
                                              return x > y;
                                          double lx = metric(next[l], 3), rx = metric(next[r], 3);
                                          return lx == rx ? l < r : lx > rx;
                                      });
                    for (size_t i = 0; i < count; ++i) {
                        size_t at = indices[i];
                        if (seen.insert(formation_key(next[at].f)).second)
                            selected.push_back(next[at]);
                    }
                }
                next = std::move(selected);
            };
            for (const auto &state : beam) {
                if (leader_expired())
                    break;
                for (const Member *m : engine.members())
                    for (const Snapshot *s : engine.snapshots()) {
                        State n;
                        if (!extend(state, m, s, n))
                            continue;
                        next.push_back(std::move(n));
                        if (next.size() > 8192)
                            trim();
                    }
            }
            trim();
            beam = std::move(next);
        }
        for (const auto &state : beam) {
            if (expired())
                break;
            retain_valid(state);
        }
    }
    finalize();
    return pool;
}
}
struct EventSearchCache::Impl {
    struct Entry {
        std::weak_ptr<const int> identity;
        std::string phase;
        std::string objective;
        std::vector<int64_t> leaders;
        std::vector<Candidate> candidates;
        PhaseSearchStats proof;
    };
    std::vector<Entry> entries;
    int64_t hits = 0, misses = 0;
};
EventSearchCache::EventSearchCache() : impl_(std::make_unique<Impl>()) {}
EventSearchCache::~EventSearchCache() = default;
Json EventSearchCache::audit() const {
    Json out = Json::object();
    out.set("phase_hits", Json(impl_->hits));
    out.set("phase_misses", Json(impl_->misses));
    out.set(
        "phase_entries",
        Json(int64_t(std::count_if(impl_->entries.begin(), impl_->entries.end(),
                                   [](const auto &entry) { return !entry.identity.expired(); }))));
    return out;
}
Json event_recommend(const Engine &engine, const RankOptions &options,
                     const Engine *challenge_engine, EventSearchCache *cache) {
    if (!engine.problem().raw.find("event"))
        throw SpecError("event 需要 problem.event，使用 Master 导入器生成");
    if (options.method != "fast" && options.method != "auto" && options.method != "exact")
        throw SpecError("未知活动 method");
    if (options.objective != "mean_score" && options.objective != "theoretical_score")
        throw SpecError("活动 objective 必须为 mean/score");
    if (!std::isfinite(options.time_limit_s) || options.time_limit_s < 0)
        throw SpecError("活动 time-limit 必须为非负数");
    const Engine &challenge_model = challenge_engine ? *challenge_engine : engine;
    const Json *ce = challenge_model.problem().raw.find("event");
    if (!ce || int_field(*ce, "id") != int_field(engine.problem().raw.at("event"), "id"))
        throw SpecError("普通曲与课题曲必须属于同一活动");
    const Json &na = engine.problem().raw.at("event").at("assumptions");
    const Json &ca = ce->at("assumptions");
    if (int_field(na, "shop_resource_id") != int_field(ca, "shop_resource_id") ||
        int_field(na, "shop_resource_type", 1) != int_field(ca, "shop_resource_type", 1))
        throw SpecError("两个阶段必须比较同一种商店货币");
    const bool has_normal_runs = na.find("normal_runs") != nullptr;
    const bool has_boost_budget = na.find("boost_budget") != nullptr;
    if (has_normal_runs && has_boost_budget)
        throw SpecError("event.assumptions 不能同时指定 boost_budget 与 normal_runs");
    const bool has_finite = has_normal_runs || has_boost_budget;
    constexpr double max_safe_int = 9007199254740991.0;
    double count = 0, budget_value = 0, initial_cp = 0;
    int64_t boost_cost = 1;
    if (has_boost_budget) {
        budget_value = positive(na, "boost_budget", 0);
        if (budget_value != std::floor(budget_value) || budget_value > max_safe_int)
            throw SpecError("boost_budget 必须为安全整数");
        boost_cost = int_field(na, "normal_boost_cost", 1);
        if (boost_cost <= 0)
            throw SpecError("normal_boost_cost 必须为正整数，不能为零");
    } else if (has_normal_runs) {
        count = positive(na, "normal_runs", 0);
        if (count != std::floor(count) || count > max_safe_int)
            throw SpecError("normal_runs 必须为安全整数");
    }
    const double cost = int_field(ca, "challenge_cp_cost", 200);
    if (cost <= 0)
        throw SpecError("challenge_cp_cost 必须为正数");
    if (has_finite) {
        initial_cp = positive(na, "initial_cp", 0);
        if (initial_cp != std::floor(initial_cp) || initial_cp > max_safe_int ||
            cost != std::floor(cost) || cost > max_safe_int)
            throw SpecError("normal_runs/initial_cp 和 challenge_cp_cost 必须为安全整数");
    }
    bool normal_complete = false, challenge_complete = false;
    PhaseSearchStats normal_stats, challenge_stats;
    const double phase_seconds = options.time_limit_s == 0 ? std::numeric_limits<double>::infinity()
                                                           : options.time_limit_s / 2;
    auto sorted_leaders = options.leaders;
    std::sort(sorted_leaders.begin(), sorted_leaders.end());
    sorted_leaders.erase(std::unique(sorted_leaders.begin(), sorted_leaders.end()),
                         sorted_leaders.end());
    auto lookup_cache = [&](const Engine &model, const std::string &phase, bool &complete,
                            PhaseSearchStats &stats, std::vector<Candidate> &out_cands) -> bool {
        if (!cache || options.method != "exact")
            return false;
        auto &entries = cache->impl_->entries;
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [](const auto &entry) { return entry.identity.expired(); }),
                      entries.end());
        const auto identity = model.cache_identity().lock();
        for (const auto &entry : entries) {
            if (entry.identity.lock() == identity && entry.phase == phase &&
                entry.objective == options.objective && entry.leaders == sorted_leaders) {
                ++cache->impl_->hits;
                complete = true;
                stats.phase_cache_hit = true;
                stats.reward_ceiling_certified = entry.proof.reward_ceiling_certified;
                stats.score_bound_enabled = entry.proof.score_bound_enabled;
                stats.score_ceiling = entry.proof.score_ceiling;
                out_cands = entry.candidates;
                return true;
            }
        }
        ++cache->impl_->misses;
        return false;
    };
    auto store_cache = [&](const Engine &model, const std::string &phase, bool complete,
                           const PhaseSearchStats &stats, const std::vector<Candidate> &cands) {
        if (!cache || options.method != "exact" || !complete)
            return;
        auto &entries = cache->impl_->entries;
        if (entries.size() >= 64)
            entries.erase(entries.begin());
        entries.push_back(
            {model.cache_identity(), phase, options.objective, sorted_leaders, cands, stats});
    };

    std::vector<Candidate> normal, challenge;
    const bool normal_cached =
        lookup_cache(engine, "normal", normal_complete, normal_stats, normal);
    const bool challenge_cached =
        lookup_cache(challenge_model, "challenge", challenge_complete, challenge_stats, challenge);

    if (!normal_cached && !challenge_cached && &engine != &challenge_model) {
        std::exception_ptr normal_ex, challenge_ex;
        std::thread normal_thread([&]() {
            try {
                normal =
                    search(engine, options, "normal", phase_seconds, normal_complete, normal_stats);
            } catch (...) {
                normal_ex = std::current_exception();
            }
        });
        try {
            challenge = search(challenge_model, options, "challenge", phase_seconds,
                               challenge_complete, challenge_stats);
        } catch (...) {
            challenge_ex = std::current_exception();
        }
        normal_thread.join();
        if (normal_ex)
            std::rethrow_exception(normal_ex);
        store_cache(engine, "normal", normal_complete, normal_stats, normal);
        if (challenge_ex)
            std::rethrow_exception(challenge_ex);
        store_cache(challenge_model, "challenge", challenge_complete, challenge_stats, challenge);
    } else {
        if (!normal_cached) {
            normal =
                search(engine, options, "normal", phase_seconds, normal_complete, normal_stats);
            store_cache(engine, "normal", normal_complete, normal_stats, normal);
        }
        if (!challenge_cached) {
            challenge = search(challenge_model, options, "challenge", phase_seconds,
                               challenge_complete, challenge_stats);
            store_cache(challenge_model, "challenge", challenge_complete, challenge_stats,
                        challenge);
        }
    }
    if (normal.empty() || challenge.empty())
        throw SpecError("活动搜索未找到满足约束的完整组队，请增加 time-limit 或检查约束");
    Json out = Json::object();
    out.set("schema", Json("ournotes-event-plan@1"));
    out.set("input_mode", Json(engine.problem().input_mode));
    out.set("reward_objective",
            Json(options.objective == "mean_score" ? "mean_reward" : "best_order_reward"));
    Json normal_assumptions = na;
    if (!na.find("cp_boost_rate"))
        normal_assumptions.set(
            "cp_boost_rate",
            Json(num_field(boost(engine.problem().raw.at("event").at("normal_boosts"),
                                 int_field(na, "normal_boost_cost")),
                           "reward_rate", 1)));
    normal_assumptions.set("cp_bonus_source", Json(str_field(na, "cp_bonus_source", "none")));
    normal_assumptions.set("score_rank_mode", Json(str_field(na, "score_rank_mode", "fixed")));
    out.set("normal_assumptions", normal_assumptions);
    out.set("challenge_assumptions", ca);
    out.set("normal_song_id", Json(engine.problem().song.id));
    out.set("challenge_song_id", Json(challenge_model.problem().song.id));
    out.set("search_method", Json(options.method));
    out.set("normal_search_audit", normal_stats.to_json());
    out.set("challenge_search_audit", challenge_stats.to_json());
    out.set("normal_search_complete", Json(normal_complete));
    out.set("challenge_search_complete", Json(challenge_complete));
    Json scope = Json::array();
    for (int64_t id : options.leaders)
        scope.push_back(Json(id));
    out.set("requested_leaders", scope);
    out.set("certified", Json(false));
    out.set("optimality_certified", Json(normal_complete && challenge_complete));
    out.set("optimality_scope", Json("input_songs_card_pools_leaders_and_reward_assumptions"));
    out.set("score_rank_verified", Json(false));
    out.set("reward_formula_calibrated", Json(false));
    Json n = Json::array(), c = Json::array();
    for (const auto &x : normal)
        n.push_back(candidate_json(x));
    for (const auto &x : challenge)
        c.push_back(candidate_json(x));
    out.set("normal_frontier", std::move(n));
    out.set("challenge_frontier", std::move(c));
    Json cycles = Json::array();
    for (size_t i = 0; i < normal.size(); ++i)
        for (size_t j = 0; j < challenge.size(); ++j) {
            const auto &a = normal[i].yield;
            const auto &b = challenge[j].yield;
            Yield y{0, a.pt + a.cp / cost * b.pt, a.shop + a.cp / cost * b.shop};
            Json x = Json::object();
            x.set("normal_candidate", Json(static_cast<int64_t>(i)));
            x.set("challenge_candidate", Json(static_cast<int64_t>(j)));
            x.set("amortized_per_normal_live", yield_json(y));
            x.set("challenge_runs_per_normal_live", Json(a.cp / cost));
            cycles.push_back(std::move(x));
        }
    auto compare_cycles = [](const Json &a, const Json &b, const std::string &primary) -> bool {
        const std::string secondary = (primary == "pt") ? "shop_currency_expected" : "pt";
        double pa = num_field(a.at("amortized_per_normal_live"), primary.c_str());
        double pb = num_field(b.at("amortized_per_normal_live"), primary.c_str());
        if (pa != pb)
            return pa > pb;
        double sa = num_field(a.at("amortized_per_normal_live"), secondary.c_str());
        double sb = num_field(b.at("amortized_per_normal_live"), secondary.c_str());
        if (sa != sb)
            return sa > sb;
        double ra = num_field(a, "challenge_runs_per_normal_live");
        double rb = num_field(b, "challenge_runs_per_normal_live");
        if (ra != rb)
            return ra > rb;
        int64_t norm_a = int_field(a, "normal_candidate");
        int64_t norm_b = int_field(b, "normal_candidate");
        if (norm_a != norm_b)
            return norm_a < norm_b;
        return int_field(a, "challenge_candidate") < int_field(b, "challenge_candidate");
    };
    Json recommended = Json::object();
    for (const char *objective : {"pt", "shop_currency_expected"}) {
        const Json *best = nullptr;
        for (const auto &cycle : cycles.items()) {
            if (!best || compare_cycles(cycle, *best, objective)) {
                best = &cycle;
            }
        }
        recommended.set(objective, best ? *best : Json());
    }
    const Candidate *best_cp = nullptr;
    for (const auto &x : normal)
        if (!best_cp || x.yield.cp > best_cp->yield.cp)
            best_cp = &x;
    recommended.set("cp", best_cp ? candidate_json(*best_cp) : Json());
    out.set("recommended", std::move(recommended));

    std::optional<int64_t> unused_boost;
    if (has_boost_budget) {
        count = std::floor(budget_value / boost_cost);
        unused_boost = static_cast<int64_t>(budget_value) % boost_cost;
        normal_assumptions.set("boost_budget", Json(static_cast<int64_t>(budget_value)));
        normal_assumptions.set("unused_boost", Json(*unused_boost));
        normal_assumptions.set("normal_runs", Json(static_cast<int64_t>(count)));
        out.set("normal_assumptions", normal_assumptions);
    }

    if (has_finite) {
        std::vector<FiniteCP> budgets;
        for (const auto &candidate : normal)
            budgets.push_back(finite_cp(candidate, static_cast<uint64_t>(count),
                                        static_cast<int64_t>(initial_cp),
                                        static_cast<int64_t>(cost)));
        out.set("finite_budget_model", Json("independent_skill_orders_expected_rewards"));
        Json finite = Json::array();
        for (size_t i = 0; i < normal.size(); ++i)
            for (size_t j = 0; j < challenge.size(); ++j) {
                const auto &budget = budgets[i];
                const double plays = budget.plays;
                Json x = Json::object();
                x.set("normal_candidate", Json(static_cast<int64_t>(i)));
                x.set("challenge_candidate", Json(static_cast<int64_t>(j)));
                x.set("challenge_runs", Json(plays));
                x.set("remaining_cp", Json(budget.remaining));
                if (normal[i].cp_distribution.size() > 1)
                    x.set("remaining_cp_distribution", budget.distribution);
                x.set("pt", Json(count * normal[i].yield.pt + plays * challenge[j].yield.pt));
                x.set("shop_currency_expected",
                      Json(count * normal[i].yield.shop + plays * challenge[j].yield.shop));
                finite.push_back(std::move(x));
            }
        auto compare_plans = [](const Json &a, const Json &b, const std::string &primary) -> bool {
            const std::string secondary = (primary == "pt") ? "shop_currency_expected" : "pt";
            double pa = num_field(a, primary.c_str());
            double pb = num_field(b, primary.c_str());
            if (pa != pb)
                return pa > pb;
            double sa = num_field(a, secondary.c_str());
            double sb = num_field(b, secondary.c_str());
            if (sa != sb)
                return sa > sb;
            double rem_cp_a = num_field(a, "remaining_cp");
            double rem_cp_b = num_field(b, "remaining_cp");
            if (rem_cp_a != rem_cp_b)
                return rem_cp_a > rem_cp_b;
            int64_t norm_a = int_field(a, "normal_candidate");
            int64_t norm_b = int_field(b, "normal_candidate");
            if (norm_a != norm_b)
                return norm_a < norm_b;
            return int_field(a, "challenge_candidate") < int_field(b, "challenge_candidate");
        };
        const Json *best_pt = nullptr;
        const Json *best_shop = nullptr;
        for (const auto &plan : finite.items()) {
            if (!best_pt || compare_plans(plan, *best_pt, "pt"))
                best_pt = &plan;
            if (!best_shop || compare_plans(plan, *best_shop, "shop_currency_expected"))
                best_shop = &plan;
        }
        Json finite_recommended = Json::object();
        finite_recommended.set("pt", best_pt ? *best_pt : Json());
        finite_recommended.set("shop_currency_expected", best_shop ? *best_shop : Json());
        if (best_pt && best_shop) {
            Json tradeoff = Json::object();
            double pt_best_pt = num_field(*best_pt, "pt");
            double shop_best_pt = num_field(*best_pt, "shop_currency_expected");
            double pt_best_shop = num_field(*best_shop, "pt");
            double shop_best_shop = num_field(*best_shop, "shop_currency_expected");
            tradeoff.set("event_points_lost_with_shop_plan", Json(pt_best_pt - pt_best_shop));
            tradeoff.set("event_items_lost_with_pt_plan", Json(shop_best_shop - shop_best_pt));
            finite_recommended.set("tradeoff_summary", tradeoff);
            out.set("finite_budget_tradeoff", std::move(tradeoff));
        }
        if (unused_boost.has_value()) {
            out.set("unused_boost", Json(*unused_boost));
        }
        out.set("recommended_finite_budget", std::move(finite_recommended));
        out.set("finite_budget", std::move(finite));
    }
    out.set("cycles", std::move(cycles));
    Json warnings = Json::array();
    if (has_finite && options.objective == "mean_score")
        warnings.push_back(
            Json("有限预算的课题曲次数、剩余 CP 和收益均为期望值，按每局独立技能顺序计算。"));
    if (options.objective == "mean_score")
        warnings.push_back(Json("平均收益按每种技能顺序分别确定分数档位、取整奖励，再求平均；单局收"
                                "益可能不同。score_rank=0 表示档位分布。"));
    warnings.push_back(
        Json("exact 完成表示已搜索或通过安全上界排除指定范围内的合法成员/Snapshot 组合；fixed 按 "
             "AP index "
             "优化技能顺序，"
             "estimated_score 枚举全部技能顺序。限时中断或 fast/auto 不证明全局最优。"));
    warnings.push_back(Json("fixed 模式以输入档位为条件；estimated_score 按未校准的预测分数匹配 "
                            "Master 阈值。minimum_index 不证明实际档位。"));
    warnings.push_back(
        Json("普通曲 B 档、3 体力样本已复现；其他档位、课题曲与完整取整流程仍待校准。"));
    warnings.push_back(Json("cycles 是长期平均收益；有限 CP 应按完整课题曲次数结算并保留余量。"));
    out.set("warnings", std::move(warnings));
    return out;
}
}
