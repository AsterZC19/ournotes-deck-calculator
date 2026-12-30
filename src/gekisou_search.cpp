#include "gekisou_internal.hpp"

#include <atomic>
#include <mutex>
#include <numeric>
#include <thread>

namespace deckcalc {
namespace gekisou_detail {

struct SlotBase {
    BP3 common{0, 0, 0};
    int64_t fixed_points = 0;
};

struct LeaderProfile {
    std::vector<SkillEffectRow> effects;
    bool simple = false;
};

inline BP3 add3(const BP3 &a, const BP3 &b) {
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}

inline int64_t floor_div_10000(int64_t value) {
    return value >= 0 ? value / 10000 : -((-value + 9999) / 10000);
}

// CardPower.mul then to_floor: trunc(a*b/10000), then binary32 floor to whole points.
BP3 pct_floor(const BP3 &base, const BP3 &pct) {
    BP3 out{0, 0, 0};
    for (int i = 0; i < 3; ++i)
        out[i] = floor_f32_div_10000(base[i] * pct[i]) * 10000;
    return out;
}

BP3 pct_uniform(const BP3 &base, int64_t pct) {
    return pct_floor(base, BP3{pct, pct, pct});
}

int64_t points_of(const BP3 &bp) {
    int64_t total = 0;
    for (int64_t value : bp)
        total += floor_div_10000(value);
    return total;
}

inline bool is_cumulative_type(int32_t type) {
    return (type & ~3) == 1500;
}

void accumulate_pct(int32_t type, int64_t value, BP3 &acc) {
    auto add = [&](int index) {
        acc[index] = static_cast<int32_t>(
            wrap_add(static_cast<int32_t>(acc[index]), static_cast<int32_t>(value)));
    };
    switch (type) {
    case 1000:
    case 1500:
        add(0);
        add(1);
        add(2);
        break;
    case 1001:
    case 1501:
        add(1);
        break;
    case 1002:
    case 1502:
        add(2);
        break;
    case 1003:
    case 1503:
        add(0);
        break;
    default:
        break;
    }
}

int64_t cumulative_count(const EngineMaster &master, int32_t id,
                         const std::vector<MemberState> &members, size_t leader) {
    if (id <= 0)
        return 1;
    auto it = master.cumulative.find(id);
    if (it == master.cumulative.end())
        return 1;
    const CumulativeRow &row = it->second;
    auto hit = [&](const MemberState &member) {
        return row.target_ids.empty() || matches_targets(master, member, row.target_ids);
    };
    int64_t count = 1;
    switch (row.type) {
    case 3000:
        count = 0;
        for (const auto &member : members)
            count += hit(member) ? 1 : 0;
        break;
    case 3001:
        count = 0;
        for (size_t i = 0; i < members.size(); ++i)
            if (i != leader && hit(members[i]))
                ++count;
        break;
    case 3002:
        count = 0;
        for (const auto &member : members)
            count += member.card.band_id == members[leader].card.band_id ? 1 : 0;
        break;
    case 3003: {
        std::set<int32_t> bands;
        for (const auto &member : members)
            if (member.card.band_id != members[leader].card.band_id)
                bands.insert(member.card.band_id);
        count = static_cast<int64_t>(bands.size());
        break;
    }
    case 3004: {
        std::set<int32_t> bands;
        for (const auto &member : members)
            bands.insert(member.card.band_id);
        count = static_cast<int64_t>(bands.size());
        break;
    }
    case 3005: {
        std::set<int32_t> types;
        for (const auto &member : members)
            types.insert(member.card.card_type);
        count = static_cast<int64_t>(types.size());
        break;
    }
    default:
        return 1;
    }
    return row.cap < 1 ? count : std::min(count, static_cast<int64_t>(row.cap));
}

bool condition_holds(const EngineMaster &master, int32_t group_id,
                     const std::vector<MemberState> &members, const MusicView *music,
                     const MemberState *target_member = nullptr) {
    if (group_id <= 0)
        return true;
    auto git = master.condition_sets.find(group_id);
    if (git == master.condition_sets.end())
        return false;
    if (git->second.empty())
        return true;
    auto any = [&](const MemberState &member, const std::vector<int32_t> &targets) {
        return matches_targets(master, member, targets);
    };
    for (const auto &set : git->second) {
        bool set_ok = true;
        for (int32_t id : set) {
            auto cit = master.conditions.find(id);
            if (cit == master.conditions.end()) {
                set_ok = false;
                break;
            }
            const ConditionRow &condition = cit->second;
            bool holds = false;
            if (condition.type == 0) {
                holds = true;
            } else if (condition.type == 3000) {
                for (const auto &member : members)
                    if (any(member, condition.target_ids)) {
                        holds = true;
                        break;
                    }
            } else if (condition.type == 3001) {
                holds = !members.empty();
                for (const auto &member : members)
                    if (!any(member, condition.target_ids)) {
                        holds = false;
                        break;
                    }
            } else if (condition.type == 4012) {
                if (condition.target_ids.empty()) {
                    holds = true;
                } else if (music) {
                    for (int32_t target : condition.target_ids) {
                        auto tit = master.targets.find(target);
                        if (tit != master.targets.end() && tit->second.live_music_type != 0 &&
                            tit->second.live_music_type == music->music_type) {
                            holds = true;
                            break;
                        }
                    }
                }
            } else if (condition.type == 4013) {
                if (music) {
                    for (int32_t target : condition.target_ids) {
                        auto tit = master.targets.find(target);
                        if (tit != master.targets.end() && tit->second.band_id != 0 &&
                            std::find(music->song_bands.begin(), music->song_bands.end(),
                                      tit->second.band_id) != music->song_bands.end()) {
                            holds = true;
                            break;
                        }
                    }
                }
            } else if (condition.type == 5000) {
                holds = target_member != nullptr && any(*target_member, condition.target_ids);
            }
            if (!(condition.positive ? holds : !holds)) {
                set_ok = false;
                break;
            }
        }
        if (set_ok)
            return true;
    }
    return false;
}

LeaderProfile leader_profile(const EngineMaster &master, const MemberState &leader) {
    LeaderProfile profile;
    auto it = master.leader_skills.find(leader.card.leader_skill_id);
    if (it != master.leader_skills.end()) {
        for (const auto &row : it->second)
            if (row.level == leader.leader_skill_level)
                profile.effects.push_back(row);
    }
    profile.simple = true;
    for (const auto &row : profile.effects)
        if (row.condition_group > 0 || row.cumulative_id > 0) {
            profile.simple = false;
            break;
        }
    return profile;
}

std::vector<BP3> leader_percents(const EngineMaster &master, const LeaderProfile &profile,
                                 const std::vector<MemberState> &members, size_t leader,
                                 const MusicView *music) {
    std::vector<BP3> out(members.size(), BP3{0, 0, 0});
    for (const auto &effect : profile.effects) {
        int64_t value =
            (is_cumulative_type(effect.type) || effect.cumulative_id > 0)
                ? wrap_mul(effect.value, static_cast<int32_t>(cumulative_count(
                                             master, effect.cumulative_id, members, leader)))
                : effect.value;
        if (effect.max_value > 0 && value > effect.max_value)
            value = effect.max_value;
        for (size_t i = 0; i < members.size(); ++i) {
            if (!effect.target_ids.empty() &&
                !matches_targets(master, members[i], effect.target_ids))
                continue;
            if (!condition_holds(master, effect.condition_group, members, music, &members[i]))
                continue;
            accumulate_pct(effect.type, value, out[i]);
        }
    }
    return out;
}

int64_t leader_points(const SlotBase &base, const BP3 &percent) {
    if (percent[0] == 0 && percent[1] == 0 && percent[2] == 0)
        return 0;
    return points_of(pct_floor(base.common, percent));
}

BP3 band_item_percent(const EngineMaster &master, const PlayerState &player,
                      const MemberState &member) {
    BP3 acc{0, 0, 0};
    const auto &card = member.card;
    for (const auto &[item_id, level] : player.band_items) {
        auto iit = master.band_items.find(item_id);
        if (iit == master.band_items.end())
            continue;
        auto lit = iit->second.levels.find(level);
        if (lit == iit->second.levels.end())
            continue;
        for (const auto &effect : lit->second) {
            for (int32_t target_id : effect.target_ids) {
                auto tit = master.targets.find(target_id);
                if (tit == master.targets.end())
                    continue;
                const TargetRow &target = tit->second;
                int hits =
                    (target.band_id > 0 && target.band_id == card.band_id ? 1 : 0) +
                    (target.character_id > 0 && target.character_id == card.character_id ? 1 : 0) +
                    (target.card_type != 0 && target.card_type == card.card_type ? 1 : 0);
                int32_t type = (effect.type == 1000 || effect.type == 1001 || effect.type == 1002 ||
                                effect.type == 1003)
                                   ? effect.type
                                   : -1;
                for (int i = 0; i < hits; ++i)
                    accumulate_pct(type, effect.value, acc);
            }
        }
    }
    return acc;
}

SlotBase slot_base(const EngineMaster &master, const PlayerState &player, const MemberState &member,
                   const MusicView *music, int32_t member_event_pct = 0) {
    BP3 base = member.own;
    if (member_event_pct)
        base = add3(base, pct_uniform(member.own, member_event_pct));

    auto rank_it = player.character_ranks.find(member.card.character_id);
    int32_t rank = rank_it == player.character_ranks.end() ? 1 : rank_it->second;
    int32_t cr = 0;
    for (const auto &[threshold, bonus] : master.character_rank_bonus)
        if (threshold <= rank)
            cr = bonus;
    int32_t ctr = 0;
    for (const auto &[threshold, bonus] : master.total_rank_bonus)
        if (threshold <= player.total_rank)
            ctr = bonus;
    auto char_mem = player.character_memory.find(member.card.character_id);
    auto music_mem =
        music ? player.music_memory.find(music->memory_key) : player.music_memory.end();
    int64_t memory = (char_mem == player.character_memory.end() ? 0 : char_mem->second) +
                     (music && music_mem != player.music_memory.end() ? music_mem->second : 0);
    int64_t flat = (static_cast<int64_t>(cr) + ctr + memory) * 10000;
    BP3 common = {base[0] + flat, base[1] + flat, base[2] + flat};
    int64_t total = points_of(common);
    total += points_of(pct_floor(common, band_item_percent(master, player, member)));
    if (music) {
        if (member.card.card_type == 99 || music->music_type == 99 ||
            member.card.card_type == music->music_type)
            total += points_of(
                pct_uniform(common, master.params.music_type_base + member.music_type_rate));
        bool tag_matched = false;
        for (int32_t tag : member.card.best_tags)
            if (std::find(music->best_tags.begin(), music->best_tags.end(), tag) !=
                music->best_tags.end()) {
                tag_matched = true;
                break;
            }
        if (tag_matched)
            total += points_of(
                pct_uniform(common, master.params.music_tag_base + member.music_tag_rate));
    }
    auto vip_it = master.vip_bonus.find(player.vip_rank);
    if (vip_it != master.vip_bonus.end() && vip_it->second)
        total += points_of(pct_uniform(common, vip_it->second));
    return {common, total};
}

int64_t snap_points(const EngineMaster &master, const SlotBase &base, const MemberState &member,
                    const SnapState *snap, int32_t snap_event_pct = 0) {
    BP3 percent{0, 0, 0};
    if (snap)
        percent = {snap->percent[0] + snap_event_pct, snap->percent[1] + snap_event_pct,
                   snap->percent[2] + snap_event_pct};
    int64_t total = (snap || snap_event_pct) ? points_of(pct_floor(base.common, percent)) : 0;
    if (snap && snap->card.card_type == member.card.card_type) {
        int64_t link = master.params.type_link_base + snap->type_link_rate;
        total += points_of(pct_uniform(base.common, link));
    }
    return total;
}

TeamPower team_power(const Json *prob, const EngineMaster &master, const PlayerState &player,
                     const std::vector<MemberState> &members,
                     const std::vector<const SnapState *> &snaps, size_t leader,
                     const MusicView *music) {
    if (prob) {
        TeamPowerResult result = calc_deckcalc_team_power(prob, master, members, snaps, leader);
        return {result.total, result.slots, {}};
    }
    LeaderProfile profile = leader_profile(master, members[leader]);
    std::vector<BP3> percents = leader_percents(master, profile, members, leader, music);
    TeamPower out;
    out.leader_percents = percents;
    out.slots.reserve(members.size());
    for (size_t i = 0; i < members.size(); ++i) {
        SlotBase base = slot_base(master, player, members[i], music);
        const SnapState *snap = i < snaps.size() ? snaps[i] : nullptr;
        double slot = static_cast<double>(base.fixed_points) +
                      static_cast<double>(snap_points(master, base, members[i], snap)) +
                      static_cast<double>(leader_points(base, percents[i]));
        out.slots.push_back(slot);
        out.total += slot;
    }
    return out;
}

std::string team_set_key(const Team &team, const std::vector<MemberState> &members) {
    std::vector<std::string> keys;
    keys.reserve(team.members.size());
    for (int member : team.members)
        keys.push_back(members[static_cast<size_t>(member)].key);
    std::sort(keys.begin(), keys.end());
    std::string out;
    for (const auto &key : keys) {
        if (!out.empty())
            out += "|";
        out += key;
    }
    return out;
}

SearchOutput search_teams(const SearchInput &input) {
    using clock = std::chrono::steady_clock;
    const auto started = clock::now();
    SearchOutput output;
    const EngineMaster &master = *input.master;
    const PlayerState &player = *input.player;
    const std::vector<MemberState> &members = *input.members;
    const std::vector<SnapState> &snaps = *input.snaps;
    const MusicView *music = input.music;
    const SearchConstraints &constraints = input.constraints;
    const int n = static_cast<int>(members.size());
    const int s = static_cast<int>(snaps.size());
    const int width = s + 1;
    const int k = std::max(1, input.k);
    const auto deadline =
        input.time_limit_ms > 0
            ? started + std::chrono::duration_cast<clock::duration>(
                            std::chrono::duration<double, std::milli>(input.time_limit_ms))
            : clock::time_point::max();
    bool timed_out = false;
    double unexplored = -std::numeric_limits<double>::infinity();
    auto expired = [&]() { return input.time_limit_ms > 0 && clock::now() > deadline; };

    std::vector<char> excluded_member(static_cast<size_t>(n), 0);
    for (int i : constraints.excluded_members)
        if (i >= 0 && i < n)
            excluded_member[static_cast<size_t>(i)] = 1;
    std::vector<char> excluded_snap(static_cast<size_t>(s), 0);
    for (int j : constraints.excluded_snaps)
        if (j >= 0 && j < s)
            excluded_snap[static_cast<size_t>(j)] = 1;
    std::vector<char> required_member(static_cast<size_t>(n), 0);
    for (int i : constraints.required_members)
        if (i >= 0 && i < n)
            required_member[static_cast<size_t>(i)] = 1;
    std::set<int> required_snap;
    for (int j : constraints.required_snaps)
        if (j >= 0 && j < s)
            required_snap.insert(j);

    const bool use_pre_power = input.pre_power != nullptr && input.pre_power->valid;
    std::vector<SlotBase> bases(static_cast<size_t>(n));
    std::vector<double> fixed_member_power(static_cast<size_t>(n), 0.0);
    for (int i = 0; i < n; ++i) {
        if (use_pre_power) {
            fixed_member_power[static_cast<size_t>(i)] =
                input.pre_power->member_fixed_power(members[static_cast<size_t>(i)]);
        } else {
            bases[static_cast<size_t>(i)] =
                slot_base(master, player, members[static_cast<size_t>(i)], music);
            fixed_member_power[static_cast<size_t>(i)] =
                static_cast<double>(bases[static_cast<size_t>(i)].fixed_points);
        }
    }

    std::vector<char> allowed_snap(static_cast<size_t>(s), 0);
    for (int j = 0; j < s; ++j)
        if (!excluded_snap[static_cast<size_t>(j)] && !constraints.no_snaps)
            allowed_snap[static_cast<size_t>(j)] = 1;

    std::vector<double> snap_power(static_cast<size_t>(n * width), 0.0);
    std::vector<double> skill_high(static_cast<size_t>(n * width), 0.0);
    std::vector<double> skill_low(static_cast<size_t>(n * width), 0.0);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < s; ++j) {
            if (!allowed_snap[static_cast<size_t>(j)])
                continue;
            if (use_pre_power) {
                snap_power[static_cast<size_t>(i * width + j)] = input.pre_power->snap_add_power(
                    members[static_cast<size_t>(i)], &snaps[static_cast<size_t>(j)]);
            } else {
                snap_power[static_cast<size_t>(i * width + j)] = static_cast<double>(
                    snap_points(master, bases[static_cast<size_t>(i)],
                                members[static_cast<size_t>(i)], &snaps[static_cast<size_t>(j)]));
            }
            if (input.skill) {
                auto range = input.skill(i, j);
                skill_low[static_cast<size_t>(i * width + j)] = range.first;
                skill_high[static_cast<size_t>(i * width + j)] = range.second;
            }
        }
        if (input.skill) {
            auto range = input.skill(i, -1);
            skill_low[static_cast<size_t>(i * width + s)] = range.first;
            skill_high[static_cast<size_t>(i * width + s)] = range.second;
        }
    }

    std::vector<double> member_bonus(static_cast<size_t>(n), 0.0);
    std::vector<double> snap_bonus(static_cast<size_t>(s), 0.0);
    for (int i = 0; i < n; ++i)
        if (input.member_bonus)
            member_bonus[static_cast<size_t>(i)] = input.member_bonus(i);
    for (int j = 0; j < s; ++j)
        if (input.snap_bonus)
            snap_bonus[static_cast<size_t>(j)] = input.snap_bonus(j);

    struct BestSnap {
        double power = 0.0;
        double weight = 0.0;
        double bonus = 0.0;
    };
    std::vector<BestSnap> best(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        auto binding = constraints.bindings.find(i);
        if (binding != constraints.bindings.end()) {
            int j = binding->second;
            int column = j < 0 ? s : j;
            best[static_cast<size_t>(i)] = {snap_power[static_cast<size_t>(i * width + column)],
                                            skill_high[static_cast<size_t>(i * width + column)],
                                            j < 0 ? 0.0 : snap_bonus[static_cast<size_t>(j)]};
            continue;
        }
        for (int j = 0; j < s; ++j) {
            if (!allowed_snap[static_cast<size_t>(j)])
                continue;
            best[static_cast<size_t>(i)].power = std::max(
                best[static_cast<size_t>(i)].power, snap_power[static_cast<size_t>(i * width + j)]);
            best[static_cast<size_t>(i)].weight =
                std::max(best[static_cast<size_t>(i)].weight,
                         skill_high[static_cast<size_t>(i * width + j)]);
            best[static_cast<size_t>(i)].bonus =
                std::max(best[static_cast<size_t>(i)].bonus, snap_bonus[static_cast<size_t>(j)]);
        }
        if (constraints.allow_empty_snaps || constraints.no_snaps) {
            best[static_cast<size_t>(i)].power = std::max(
                best[static_cast<size_t>(i)].power, snap_power[static_cast<size_t>(i * width + s)]);
            best[static_cast<size_t>(i)].weight =
                std::max(best[static_cast<size_t>(i)].weight,
                         skill_high[static_cast<size_t>(i * width + s)]);
        }
    }

    const bool can_prune_classes = input.prune_snap_classes && input.snap_skill_class != nullptr &&
                                   !constraints.min_bonus.has_value() &&
                                   !constraints.max_bonus.has_value();

    std::vector<std::vector<int>> options(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        auto binding = constraints.bindings.find(i);
        if (binding != constraints.bindings.end()) {
            options[static_cast<size_t>(i)].push_back(binding->second);
            continue;
        }
        auto &opt = options[static_cast<size_t>(i)];
        for (int j = 0; j < s; ++j)
            if (allowed_snap[static_cast<size_t>(j)])
                opt.push_back(j);
        if (constraints.allow_empty_snaps || constraints.no_snaps)
            opt.push_back(-1);
        std::sort(opt.begin(), opt.end(), [&](int a, int b) {
            int col_a = a < 0 ? s : a;
            int col_b = b < 0 ? s : b;
            double pa = snap_power[static_cast<size_t>(i * width + col_a)];
            double pb = snap_power[static_cast<size_t>(i * width + col_b)];
            if (pa != pb)
                return pa > pb;
            return a < b;
        });
        if (can_prune_classes) {
            // Pigeonhole principle: at most 4 other slots (+ external bindings) can consume
            // snapshots from the same equivalence class.
            const int per_class_cap = 5 + static_cast<int>(constraints.bindings.size());
            std::unordered_map<int, int> class_nonreq_count;
            std::vector<int> kept_nonreq_cols;
            kept_nonreq_cols.reserve(opt.size());
            std::vector<int> filtered;
            filtered.reserve(opt.size());
            for (int snap : opt) {
                if (snap >= 0 && required_snap.count(snap)) {
                    filtered.push_back(snap);
                    continue;
                }
                int col = snap < 0 ? s : snap;
                int cls = (*input.snap_skill_class)[static_cast<size_t>(i * width + col)];
                if (class_nonreq_count[cls] >= per_class_cap)
                    continue;
                if (input.skill_dominates) {
                    int dom_cnt = 0;
                    for (int prev_col : kept_nonreq_cols) {
                        if (input.skill_dominates(i, prev_col, col) && ++dom_cnt >= per_class_cap)
                            break;
                    }
                    if (dom_cnt >= per_class_cap)
                        continue;
                }
                ++class_nonreq_count[cls];
                kept_nonreq_cols.push_back(col);
                filtered.push_back(snap);
            }
            opt = std::move(filtered);
        }
    }

    // Precompute per-member skill classes (each class holds required snaps + top-5 non-required
    // snaps, exact by pigeonhole principle) ordered by power + heuristic skill proxy.
    struct MemberClassGroup {
        int cls = 0;
        std::vector<int> snaps;
        double max_power = -std::numeric_limits<double>::infinity();
        double max_rank = -std::numeric_limits<double>::infinity();
    };
    std::vector<std::vector<MemberClassGroup>> member_classes(static_cast<size_t>(n));
    if (can_prune_classes) {
        for (int i = 0; i < n; ++i) {
            std::unordered_map<int, size_t> cls_to_idx;
            for (int snap : options[static_cast<size_t>(i)]) {
                const int col = snap < 0 ? s : snap;
                const int cls = (*input.snap_skill_class)[static_cast<size_t>(i * width + col)];
                const double p = snap_power[static_cast<size_t>(i * width + col)];
                const double rk = p + skill_low[static_cast<size_t>(i * width + col)];
                auto it = cls_to_idx.find(cls);
                if (it == cls_to_idx.end()) {
                    const size_t idx = member_classes[static_cast<size_t>(i)].size();
                    cls_to_idx[cls] = idx;
                    member_classes[static_cast<size_t>(i)].push_back({cls, {snap}, p, rk});
                } else {
                    auto &grp = member_classes[static_cast<size_t>(i)][it->second];
                    grp.snaps.push_back(snap);
                    grp.max_power = std::max(grp.max_power, p);
                    grp.max_rank = std::max(grp.max_rank, rk);
                }
            }
            std::sort(member_classes[static_cast<size_t>(i)].begin(),
                      member_classes[static_cast<size_t>(i)].end(),
                      [](const MemberClassGroup &a, const MemberClassGroup &b) {
                          if (a.max_rank != b.max_rank)
                              return a.max_rank > b.max_rank;
                          if (a.max_power != b.max_power)
                              return a.max_power > b.max_power;
                          return a.cls < b.cls;
                      });
        }
    }

    // Filter out leaders that conflict with required_members of the same character.
    std::vector<int> leaders;
    for (int i = 0; i < n; ++i) {
        if (excluded_member[static_cast<size_t>(i)] ||
            (constraints.leader.has_value() && *constraints.leader != i))
            continue;
        const int32_t lc = members[static_cast<size_t>(i)].card.character_id;
        bool conflicts_required = false;
        for (int req : constraints.required_members) {
            if (req != i && req >= 0 && req < n &&
                members[static_cast<size_t>(req)].card.character_id == lc) {
                conflicts_required = true;
                break;
            }
        }
        if (!conflicts_required)
            leaders.push_back(i);
    }

    // Rank leaders by estimated team power (including leader skill bonus), respecting
    // required_members and probing band/type/distinct-band/distinct-type/target synergy teams.
    auto leader_target_match = [&](const MemberState &lm, const MemberState &cand) -> bool {
        if (use_pre_power) {
            auto cmit = input.pre_power->cat_members.find(lm.card.id);
            int32_t lsid = (cmit != input.pre_power->cat_members.end() &&
                            cmit->second.leader_skill.has_value())
                               ? *cmit->second.leader_skill
                               : lm.card.leader_skill_id;
            auto lsit = input.pre_power->leader_skills.find(lsid);
            if (lsit == input.pre_power->leader_skills.end())
                return false;
            int32_t lv = lm.leader_skill_level > 0 ? lm.leader_skill_level : 5;
            for (const auto &eff : lsit->second) {
                if (eff.level != 0 && eff.level != lv)
                    continue;
                if (!eff.targets.empty() && input.pre_power->match_cat_targets(cand, eff.targets))
                    return true;
                if (!eff.cumulative_targets.empty() &&
                    input.pre_power->match_cat_targets(cand, eff.cumulative_targets))
                    return true;
            }
            return false;
        }
        LeaderProfile prof = leader_profile(master, lm);
        for (const auto &eff : prof.effects) {
            if (!eff.target_ids.empty() && matches_targets(master, cand, eff.target_ids))
                return true;
        }
        return false;
    };
    std::vector<double> leader_score(static_cast<size_t>(n), 0.0);
    for (int l : leaders) {
        const MemberState &lm = members[static_cast<size_t>(l)];
        double est =
            fixed_member_power[static_cast<size_t>(l)] + best[static_cast<size_t>(l)].power;
        std::vector<int> req_mates;
        std::unordered_set<int32_t> req_chars;
        req_chars.insert(lm.card.character_id);
        bool req_ok = true;
        for (int req : constraints.required_members) {
            if (req == l || req < 0 || req >= n)
                continue;
            int32_t ch = members[static_cast<size_t>(req)].card.character_id;
            if (!req_chars.insert(ch).second) {
                req_ok = false;
                break;
            }
            req_mates.push_back(req);
        }
        if (!req_ok || req_mates.size() > 4) {
            leader_score[static_cast<size_t>(l)] = est;
            continue;
        }
        const size_t need = 4 - req_mates.size();
        std::map<int32_t, int> best_by_char;
        for (int m = 0; m < n; ++m) {
            if (m == l || excluded_member[static_cast<size_t>(m)])
                continue;
            const int32_t ch = members[static_cast<size_t>(m)].card.character_id;
            if (req_chars.count(ch))
                continue;
            const double pm =
                fixed_member_power[static_cast<size_t>(m)] + best[static_cast<size_t>(m)].power;
            auto it = best_by_char.find(ch);
            if (it == best_by_char.end()) {
                best_by_char[ch] = m;
            } else {
                const double prev = fixed_member_power[static_cast<size_t>(it->second)] +
                                    best[static_cast<size_t>(it->second)].power;
                if (pm > prev)
                    it->second = m;
            }
        }
        std::vector<int> mates;
        mates.reserve(best_by_char.size());
        for (const auto &[_, m] : best_by_char)
            mates.push_back(m);
        auto score_probe = [&](const std::vector<int> &probe_idx) -> double {
            if (probe_idx.size() < 5)
                return est;
            std::vector<MemberState> states;
            states.reserve(5);
            for (int idx : probe_idx)
                states.push_back(members[static_cast<size_t>(idx)]);
            double tot = 0.0;
            if (use_pre_power) {
                auto ld = input.pre_power->leader_slot_powers(states, 0);
                for (size_t sl = 0; sl < 5; ++sl)
                    tot += fixed_member_power[static_cast<size_t>(probe_idx[sl])] +
                           best[static_cast<size_t>(probe_idx[sl])].power + ld[sl];
            } else {
                LeaderProfile prof = leader_profile(master, lm);
                auto pcts = leader_percents(master, prof, states, 0, music);
                for (size_t sl = 0; sl < 5; ++sl) {
                    const auto &b = bases[static_cast<size_t>(probe_idx[sl])];
                    tot += static_cast<double>(b.fixed_points) +
                           static_cast<double>(leader_points(b, pcts[sl])) +
                           best[static_cast<size_t>(probe_idx[sl])].power;
                }
            }
            return tot;
        };
        auto try_probe = [&](const std::vector<int> &pool) {
            std::vector<int> probe{l};
            probe.insert(probe.end(), req_mates.begin(), req_mates.end());
            for (size_t i = 0; i < need && i < pool.size(); ++i)
                probe.push_back(pool[i]);
            if (probe.size() == 5)
                est = std::max(est, score_probe(probe));
        };
        if (mates.size() >= need) {
            std::sort(mates.begin(), mates.end(), [&](int a, int b) {
                return fixed_member_power[static_cast<size_t>(a)] +
                           best[static_cast<size_t>(a)].power >
                       fixed_member_power[static_cast<size_t>(b)] +
                           best[static_cast<size_t>(b)].power;
            });
            try_probe(mates);
            std::vector<int> same_band, same_type, target_match, diff_band, diff_type;
            std::unordered_set<int32_t> seen_bands{lm.card.band_id};
            std::unordered_set<int32_t> seen_types{lm.card.card_type};
            for (int rm : req_mates) {
                seen_bands.insert(members[static_cast<size_t>(rm)].card.band_id);
                seen_types.insert(members[static_cast<size_t>(rm)].card.card_type);
            }
            for (int m : mates) {
                const auto &mc = members[static_cast<size_t>(m)];
                if (mc.card.band_id == lm.card.band_id)
                    same_band.push_back(m);
                if (mc.card.card_type == lm.card.card_type)
                    same_type.push_back(m);
                if (leader_target_match(lm, mc))
                    target_match.push_back(m);
                if (seen_bands.insert(mc.card.band_id).second)
                    diff_band.push_back(m);
                if (seen_types.insert(mc.card.card_type).second)
                    diff_type.push_back(m);
            }
            if (same_band.size() >= need)
                try_probe(same_band);
            if (same_type.size() >= need)
                try_probe(same_type);
            if (target_match.size() >= need)
                try_probe(target_match);
            auto fill_pool = [&](std::vector<int> &pref) {
                if (pref.size() >= need)
                    try_probe(pref);
                else {
                    for (int m : mates) {
                        if (std::find(pref.begin(), pref.end(), m) == pref.end())
                            pref.push_back(m);
                        if (pref.size() >= need)
                            break;
                    }
                    try_probe(pref);
                }
            };
            if (!diff_band.empty())
                fill_pool(diff_band);
            if (!diff_type.empty())
                fill_pool(diff_type);
        }
        leader_score[static_cast<size_t>(l)] = est;
    }
    std::sort(leaders.begin(), leaders.end(), [&](int a, int b) {
        if (leader_score[static_cast<size_t>(a)] != leader_score[static_cast<size_t>(b)])
            return leader_score[static_cast<size_t>(a)] > leader_score[static_cast<size_t>(b)];
        return a < b;
    });
    const bool use_sharding = input.shard_index && input.shard_count && *input.shard_count > 1;
    const int shard_idx = use_sharding ? *input.shard_index : 0;
    const int shard_cnt = use_sharding ? *input.shard_count : 1;
    const bool shard_by_leaders =
        use_sharding && (static_cast<int>(leaders.size()) >= shard_cnt * 2);
    const bool shard_inner = use_sharding && !shard_by_leaders;
    if (shard_by_leaders) {
        std::vector<int> mine;
        for (size_t pos = 0; pos < leaders.size(); ++pos)
            if (static_cast<int>(pos % static_cast<size_t>(shard_cnt)) == shard_idx)
                mine.push_back(leaders[pos]);
        leaders = std::move(mine);
    }
    int64_t inner_team_seq = 0;

    auto limit = [&]() {
        double value = input.floor.value_or(-std::numeric_limits<double>::infinity());
        if (static_cast<int>(output.hits.size()) >= k)
            value = std::max(value, output.hits[static_cast<size_t>(k - 1)].key);
        return value;
    };
    auto request_stop = [&]() { timed_out = true; };

    std::vector<int> match_cand_snaps;
    match_cand_snaps.reserve(static_cast<size_t>(std::max(s, 1)));
    std::vector<uint8_t> match_snap_elig(static_cast<size_t>(std::max(s, 1)), 0);
    std::vector<int8_t> match_assigned;

    for (int leader : leaders) {
        if (timed_out)
            break;
        if (expired()) {
            unexplored = std::numeric_limits<double>::infinity();
            request_stop();
            break;
        }
        const MemberState &leader_member = members[static_cast<size_t>(leader)];
        int32_t leader_character = leader_member.card.character_id;
        bool leader_conflicts_required = false;
        for (int i : constraints.required_members)
            if (i != leader && i >= 0 && i < n &&
                members[static_cast<size_t>(i)].card.character_id == leader_character) {
                leader_conflicts_required = true;
                break;
            }
        if (leader_conflicts_required)
            continue;
        ++output.stats.leaders;

        std::map<int32_t, std::vector<int>> groups;
        for (int i = 0; i < n; ++i) {
            if (i == leader || excluded_member[static_cast<size_t>(i)])
                continue;
            int32_t character = members[static_cast<size_t>(i)].card.character_id;
            if (character == leader_character)
                continue;
            groups[character].push_back(i);
        }
        if (groups.empty())
            continue;

        std::vector<std::vector<int>> forced;
        std::vector<std::vector<int>> free;
        bool impossible = false;
        for (auto &[_, list] : groups) {
            std::vector<int> must;
            for (int i : list)
                if (required_member[static_cast<size_t>(i)])
                    must.push_back(i);
            if (must.size() > 1) {
                impossible = true;
                break;
            }
            std::vector<std::vector<int>> &target = must.empty() ? free : forced;
            std::vector<int> ordered = must.empty() ? list : must;
            std::sort(ordered.begin(), ordered.end(), [&](int a, int b) {
                double pa =
                    fixed_member_power[static_cast<size_t>(a)] + best[static_cast<size_t>(a)].power;
                double pb =
                    fixed_member_power[static_cast<size_t>(b)] + best[static_cast<size_t>(b)].power;
                return pa > pb;
            });
            target.push_back(std::move(ordered));
        }
        if (impossible || forced.size() > 4)
            continue;
        std::sort(free.begin(), free.end(),
                  [&](const std::vector<int> &a, const std::vector<int> &b) {
                      double pa = fixed_member_power[static_cast<size_t>(a.front())] +
                                  best[static_cast<size_t>(a.front())].power;
                      double pb = fixed_member_power[static_cast<size_t>(b.front())] +
                                  best[static_cast<size_t>(b.front())].power;
                      return pa > pb;
                  });
        std::vector<std::vector<int>> characters = forced;
        characters.insert(characters.end(), free.begin(), free.end());
        if (static_cast<int>(characters.size()) < 4)
            continue;
        const size_t forced_count = forced.size();
        bool shard_by_slot0 = false;
        if (shard_inner && leaders.size() == 1) {
            int64_t possible_teams = 1;
            for (const auto &ch : forced) {
                possible_teams *= static_cast<int64_t>(ch.size());
                if (possible_teams >= shard_cnt * 2)
                    break;
            }
            const size_t need_free = 4 - forced_count;
            if (possible_teams < shard_cnt * 2 && need_free > 0) {
                std::function<void(size_t, size_t, int64_t)> count_free =
                    [&](size_t idx, size_t rem, int64_t prod) {
                        if (possible_teams >= shard_cnt * 2)
                            return;
                        if (rem == 0) {
                            possible_teams += prod;
                            return;
                        }
                        if (free.size() - idx < rem)
                            return;
                        const int64_t next_prod = prod * static_cast<int64_t>(free[idx].size());
                        if (next_prod >= shard_cnt * 2) {
                            possible_teams = shard_cnt * 2;
                            return;
                        }
                        count_free(idx + 1, rem - 1, next_prod);
                        count_free(idx + 1, rem, prod);
                    };
                const int64_t base_teams = possible_teams;
                possible_teams = 0;
                count_free(0, need_free, base_teams);
            }
            shard_by_slot0 = (possible_teams < shard_cnt * 2);
        }

        std::vector<int> chosen;
        chosen.reserve(4);
        std::function<void(size_t)> choose_members = [&](size_t index) {
            if (timed_out || index > characters.size())
                return;
            if (chosen.size() == 4) {
                if (shard_inner && !shard_by_slot0) {
                    if ((inner_team_seq++ % shard_cnt) != shard_idx)
                        return;
                }
                std::vector<int> team_members;
                team_members.push_back(leader);
                team_members.insert(team_members.end(), chosen.begin(), chosen.end());
                Team team;
                team.members = team_members;
                team.snaps.assign(5, -1);
                if (expired()) {
                    unexplored = std::numeric_limits<double>::infinity();
                    request_stop();
                    return;
                }

                std::vector<MemberState> team_states;
                team_states.reserve(team_members.size());
                for (int member : team_members)
                    team_states.push_back(members[static_cast<size_t>(member)]);
                std::vector<double> base_power(team_members.size(), 0.0);
                if (use_pre_power) {
                    auto ld_powers = input.pre_power->leader_slot_powers(team_states, 0);
                    for (size_t slot = 0; slot < team_members.size(); ++slot) {
                        base_power[slot] =
                            fixed_member_power[static_cast<size_t>(team_members[slot])] +
                            ld_powers[slot];
                    }
                } else {
                    LeaderProfile team_profile = leader_profile(master, leader_member);
                    std::vector<BP3> percents =
                        leader_percents(master, team_profile, team_states, 0, music);
                    for (size_t slot = 0; slot < team_members.size(); ++slot) {
                        const auto &base = bases[static_cast<size_t>(team_members[slot])];
                        base_power[slot] = static_cast<double>(base.fixed_points) +
                                           static_cast<double>(leader_points(base, percents[slot]));
                    }
                }
                if (input.member_upper_bound) {
                    double max_team_power = 0.0;
                    for (size_t slot = 0; slot < team_members.size(); ++slot)
                        max_team_power +=
                            base_power[slot] + best[static_cast<size_t>(team_members[slot])].power;
                    if (input.member_upper_bound(team_members, max_team_power) < limit())
                        return;
                }

                std::vector<char> used(static_cast<size_t>(std::max(s, 1)), 0);
                for (const auto &[member, snap] : constraints.bindings) {
                    if (snap >= 0 && snap < s &&
                        std::find(team_members.begin(), team_members.end(), member) ==
                            team_members.end())
                        used[static_cast<size_t>(snap)] = 1;
                }
                double member_total_bonus = 0.0;
                for (int member : team_members)
                    member_total_bonus += member_bonus[static_cast<size_t>(member)];

                const std::string cur_set_key = team_set_key(team, members);
                auto record_exact_hit = [&](const Team &eval_team, const Totals &totals,
                                            SearchExact &&exact) {
                    size_t existing = output.hits.size();
                    for (size_t i = 0; i < output.hits.size(); ++i)
                        if (output.hits[i].set_key == cur_set_key) {
                            existing = i;
                            break;
                        }
                    if (existing < output.hits.size() && output.hits[existing].key >= exact.key)
                        return;
                    SearchHit hit;
                    hit.team = eval_team;
                    hit.set_key = cur_set_key;
                    hit.power = exact.power;
                    hit.slot_powers = std::move(exact.slot_powers);
                    hit.totals = totals;
                    hit.key = exact.key;
                    hit.detail = std::move(exact.detail);
                    if (existing < output.hits.size())
                        output.hits.erase(output.hits.begin() + static_cast<ptrdiff_t>(existing));
                    size_t at = output.hits.size();
                    while (at > 0 && output.hits[at - 1].key < hit.key)
                        --at;
                    output.hits.insert(output.hits.begin() + static_cast<ptrdiff_t>(at),
                                       std::move(hit));
                    if (static_cast<int>(output.hits.size()) > k)
                        output.hits.resize(static_cast<size_t>(k));
                };

                if (can_prune_classes) {
                    // Enumerate 5-slot skill-class tuples and solve exact max-weight distinct
                    // snapshot matching per tuple, evaluating immediately so results arrive fast.
                    const double base_sum =
                        std::accumulate(base_power.begin(), base_power.end(), 0.0);
                    std::array<const std::vector<MemberClassGroup> *, 5> slot_classes{};
                    bool any_empty_class = false;
                    for (size_t sl = 0; sl < 5; ++sl) {
                        slot_classes[sl] = &member_classes[static_cast<size_t>(team_members[sl])];
                        if (slot_classes[sl]->empty()) {
                            any_empty_class = true;
                            break;
                        }
                    }
                    if (any_empty_class)
                        return;

                    auto match_class_tuple = [&](const std::array<size_t, 5> &cls_idx,
                                                 std::vector<int> &out_snaps,
                                                 double &out_total_power) -> bool {
                        // 1. Verify every required snapshot is present in at least one chosen
                        // class.
                        for (int req : required_snap) {
                            if (used[static_cast<size_t>(req)])
                                return false;
                            bool covered = false;
                            for (size_t sl = 0; sl < 5; ++sl) {
                                const auto &snaps_vec = (*slot_classes[sl])[cls_idx[sl]].snaps;
                                if (std::find(snaps_vec.begin(), snaps_vec.end(), req) !=
                                    snaps_vec.end()) {
                                    covered = true;
                                    break;
                                }
                            }
                            if (!covered)
                                return false;
                        }

                        // 2. Fast greedy path: pick the best non-externally-used snap per slot.
                        std::array<int, 5> fast_snaps{-1, -1, -1, -1, -1};
                        double fast_power = base_sum;
                        bool fast_ok = true;
                        for (size_t sl = 0; sl < 5; ++sl) {
                            const auto &snaps_vec = (*slot_classes[sl])[cls_idx[sl]].snaps;
                            int chosen_snap = -2;
                            for (int snap : snaps_vec) {
                                if (snap >= 0 && used[static_cast<size_t>(snap)])
                                    continue;
                                chosen_snap = snap;
                                break;
                            }
                            if (chosen_snap == -2) {
                                fast_ok = false;
                                break;
                            }
                            if (chosen_snap >= 0) {
                                for (size_t prev = 0; prev < sl; ++prev) {
                                    if (fast_snaps[prev] == chosen_snap) {
                                        fast_ok = false;
                                        break;
                                    }
                                }
                            }
                            if (!fast_ok)
                                break;
                            fast_snaps[sl] = chosen_snap;
                            const int col = chosen_snap < 0 ? s : chosen_snap;
                            fast_power +=
                                snap_power[static_cast<size_t>(team_members[sl] * width + col)];
                        }
                        if (fast_ok && !required_snap.empty()) {
                            for (int req : required_snap) {
                                if (std::find(fast_snaps.begin(), fast_snaps.end(), req) ==
                                    fast_snaps.end()) {
                                    fast_ok = false;
                                    break;
                                }
                            }
                        }
                        if (fast_ok) {
                            out_snaps.assign(fast_snaps.begin(), fast_snaps.end());
                            out_total_power = fast_power;
                            return true;
                        }

                        // 3. Exact 5-slot bitmask DP over the <=30 union of class snapshots.
                        match_cand_snaps.clear();
                        std::array<bool, 5> slot_allows_empty{false, false, false, false, false};
                        for (size_t sl = 0; sl < 5; ++sl) {
                            const uint8_t bit = static_cast<uint8_t>(1u << sl);
                            for (int snap : (*slot_classes[sl])[cls_idx[sl]].snaps) {
                                if (snap < 0) {
                                    slot_allows_empty[sl] = true;
                                    continue;
                                }
                                if (used[static_cast<size_t>(snap)])
                                    continue;
                                if (match_snap_elig[static_cast<size_t>(snap)] == 0)
                                    match_cand_snaps.push_back(snap);
                                match_snap_elig[static_cast<size_t>(snap)] |= bit;
                            }
                        }

                        const size_t num_cands = match_cand_snaps.size();
                        constexpr int kStates = 32;
                        constexpr double kNegInf = -std::numeric_limits<double>::infinity();
                        std::array<double, kStates> dp{}, next_dp{};
                        dp.fill(kNegInf);
                        dp[0] = base_sum;
                        if (match_assigned.size() < num_cands * kStates)
                            match_assigned.resize(num_cands * kStates);

                        for (size_t ci = 0; ci < num_cands; ++ci) {
                            const int snap = match_cand_snaps[ci];
                            const bool is_req = required_snap.count(snap) > 0;
                            const size_t off = ci * kStates;
                            if (is_req) {
                                next_dp.fill(kNegInf);
                                std::fill(match_assigned.begin() + static_cast<ptrdiff_t>(off),
                                          match_assigned.begin() +
                                              static_cast<ptrdiff_t>(off + kStates),
                                          static_cast<int8_t>(-2));
                            } else {
                                next_dp = dp;
                                for (int mask = 0; mask < kStates; ++mask)
                                    match_assigned[off + static_cast<size_t>(mask)] =
                                        (dp[static_cast<size_t>(mask)] > kNegInf) ? -1 : -2;
                            }
                            const uint8_t eligible_slots =
                                match_snap_elig[static_cast<size_t>(snap)];
                            for (int mask = 0; mask < kStates; ++mask) {
                                if (dp[static_cast<size_t>(mask)] == kNegInf)
                                    continue;
                                const uint8_t free_elig =
                                    static_cast<uint8_t>(eligible_slots & (~mask));
                                for (int sl = 0; sl < 5; ++sl) {
                                    if (!(free_elig & (1u << sl)))
                                        continue;
                                    const int target = mask | (1 << sl);
                                    const double val = dp[static_cast<size_t>(mask)] +
                                                       snap_power[static_cast<size_t>(
                                                           team_members[sl] * width + snap)];
                                    if (val > next_dp[static_cast<size_t>(target)]) {
                                        next_dp[static_cast<size_t>(target)] = val;
                                        match_assigned[off + static_cast<size_t>(target)] =
                                            static_cast<int8_t>(sl);
                                    }
                                }
                            }
                            dp = next_dp;
                        }
                        for (int snap : match_cand_snaps)
                            match_snap_elig[static_cast<size_t>(snap)] = 0;

                        // Find best final mask where every remaining unset bit allows empty snap.
                        int best_mask = -1;
                        double best_val = kNegInf;
                        for (int mask = 0; mask < kStates; ++mask) {
                            if (dp[static_cast<size_t>(mask)] == kNegInf)
                                continue;
                            bool ok = true;
                            double total_p = dp[static_cast<size_t>(mask)];
                            for (int sl = 0; sl < 5; ++sl) {
                                if (!(mask & (1 << sl))) {
                                    if (!slot_allows_empty[static_cast<size_t>(sl)]) {
                                        ok = false;
                                        break;
                                    }
                                    total_p += snap_power[static_cast<size_t>(
                                        team_members[sl] * width + s)];
                                }
                            }
                            if (ok && total_p > best_val) {
                                best_val = total_p;
                                best_mask = mask;
                            }
                        }
                        if (best_mask < 0)
                            return false;
                        out_snaps.assign(5, -1);
                        int cur_mask = best_mask;
                        for (int ci = static_cast<int>(num_cands) - 1; ci >= 0; --ci) {
                            const int8_t sl = match_assigned[static_cast<size_t>(ci) * kStates +
                                                             static_cast<size_t>(cur_mask)];
                            if (sl >= 0) {
                                out_snaps[static_cast<size_t>(sl)] =
                                    match_cand_snaps[static_cast<size_t>(ci)];
                                cur_mask ^= (1 << sl);
                            }
                        }
                        out_total_power = best_val;
                        return true;
                    };

                    std::array<double, 6> rem_max_snap{};
                    for (int sl = 4; sl >= 0; --sl) {
                        double best_p = -std::numeric_limits<double>::infinity();
                        for (const auto &grp : *slot_classes[static_cast<size_t>(sl)])
                            best_p = std::max(best_p, grp.max_power);
                        rem_max_snap[static_cast<size_t>(sl)] =
                            rem_max_snap[static_cast<size_t>(sl + 1)] + best_p;
                    }
                    const size_t shard_slot =
                        (shard_by_slot0 && slot_classes[0]->size() < static_cast<size_t>(shard_cnt) &&
                         slot_classes[1]->size() >= slot_classes[0]->size())
                            ? 1
                            : 0;

                    std::array<size_t, 5> cls_idx{};
                    std::array<int, 5> rep_cols{};
                    std::vector<int> matched_snaps(5, -1);
                    std::function<void(size_t, double)> walk_class_tuples =
                        [&](size_t slot, double prefix_power) {
                            if (timed_out)
                                return;
                            ++output.stats.snap_nodes;
                            if ((output.stats.snap_nodes & 63) == 0 && expired()) {
                                unexplored = std::numeric_limits<double>::infinity();
                                request_stop();
                                return;
                            }
                            if (slot == 5) {
                                double matched_power = 0.0;
                                if (!match_class_tuple(cls_idx, matched_snaps, matched_power))
                                    return;
                                if (input.leaf_upper_bound) {
                                    if (input.leaf_upper_bound(team_members, rep_cols,
                                                               matched_power) < limit())
                                        return;
                                } else if (input.member_upper_bound &&
                                           input.member_upper_bound(team_members, matched_power) <
                                               limit()) {
                                    return;
                                }
                                Totals totals{matched_power, 0.0, 0.0, member_total_bonus};
                                if (input.bound && input.bound(totals) < limit())
                                    return;
                                ++output.stats.candidates;
                                if (expired()) {
                                    unexplored = std::numeric_limits<double>::infinity();
                                    request_stop();
                                    return;
                                }
                                team.snaps = matched_snaps;
                                SearchExact exact;
                                if (input.exact_with_power &&
                                    (!use_pre_power || input.pre_power->round_mode !=
                                                           PrecomputedProbPower::RoundMode::None)) {
                                    std::vector<double> slot_powers(5, 0.0);
                                    for (size_t sl = 0; sl < 5; ++sl) {
                                        int member = team_members[sl];
                                        int col = matched_snaps[sl] < 0 ? s : matched_snaps[sl];
                                        slot_powers[sl] =
                                            base_power[sl] +
                                            snap_power[static_cast<size_t>(member * width + col)];
                                    }
                                    exact =
                                        input.exact_with_power(team, matched_power, slot_powers);
                                } else {
                                    exact = input.exact(team);
                                }
                                ++output.stats.exact;
                                record_exact_hit(team, totals, std::move(exact));
                                return;
                            }
                            const auto &classes = *slot_classes[slot];
                            const size_t cnt = classes.size();
                            for (size_t ci = 0; ci < cnt; ++ci) {
                                if (shard_by_slot0 && slot == shard_slot &&
                                    static_cast<int>(ci % static_cast<size_t>(shard_cnt)) !=
                                        shard_idx)
                                    continue;
                                cls_idx[slot] = ci;
                                const int first_snap = classes[ci].snaps[0];
                                rep_cols[slot] = first_snap < 0 ? s : first_snap;
                                const double next_power = prefix_power + classes[ci].max_power;
                                if (input.prefix_upper_bound && slot < 4) {
                                    const double ub_power = next_power + rem_max_snap[slot + 1];
                                    if (input.prefix_upper_bound(team_members, rep_cols, slot + 1,
                                                                 ub_power) < limit())
                                        continue;
                                }
                                walk_class_tuples(slot + 1, next_power);
                                if (timed_out)
                                    return;
                            }
                        };
                    walk_class_tuples(0, base_sum);
                    return;
                }

                std::vector<int> assignment(team_members.size(), -1);
                std::function<void(size_t, double, double, double, double)> walk =
                    [&](size_t slot, double power, double weight, double weight_low, double bonus) {
                        if (timed_out)
                            return;
                        ++output.stats.snap_nodes;
                        if ((output.stats.snap_nodes & 1023) == 0 && expired()) {
                            unexplored = std::numeric_limits<double>::infinity();
                            request_stop();
                            return;
                        }
                        if (slot == team_members.size()) {
                            int missing = 0;
                            for (int j : required_snap)
                                if (!used[static_cast<size_t>(j)])
                                    ++missing;
                            if (missing)
                                return;
                            Totals totals{power, weight, weight_low, bonus};
                            if (constraints.min_bonus && bonus < *constraints.min_bonus)
                                return;
                            if (constraints.max_bonus && bonus > *constraints.max_bonus)
                                return;
                            if (input.bound && input.bound(totals) < limit())
                                return;
                            if (input.interval) {
                                auto range = input.interval(team, totals);
                                if (range.second < limit())
                                    return;
                            }
                            ++output.stats.candidates;
                            team.snaps = assignment;
                            SearchExact exact = input.exact(team);
                            ++output.stats.exact;
                            record_exact_hit(team, totals, std::move(exact));
                            return;
                        }
                        int member = team_members[slot];
                        for (int snap : options[static_cast<size_t>(member)]) {
                            if (snap >= 0 && used[static_cast<size_t>(snap)])
                                continue;
                            if (snap >= 0)
                                used[static_cast<size_t>(snap)] = 1;
                            assignment[slot] = snap;
                            int column = snap < 0 ? s : snap;
                            walk(slot + 1,
                                 power + snap_power[static_cast<size_t>(member * width + column)],
                                 weight + skill_high[static_cast<size_t>(member * width + column)],
                                 weight_low +
                                     skill_low[static_cast<size_t>(member * width + column)],
                                 bonus + member_bonus[static_cast<size_t>(member)] +
                                     (snap < 0 ? 0.0 : snap_bonus[static_cast<size_t>(snap)]));
                            if (snap >= 0)
                                used[static_cast<size_t>(snap)] = 0;
                            if (timed_out)
                                return;
                        }
                        assignment[slot] = -1;
                    };
                walk(0, std::accumulate(base_power.begin(), base_power.end(), 0.0), 0.0, 0.0,
                     member_total_bonus);
                return;
            }
            if (characters.size() - index < 4 - chosen.size())
                return;
            if (index < forced_count) {
                for (int candidate : characters[index]) {
                    chosen.push_back(candidate);
                    choose_members(index + 1);
                    chosen.pop_back();
                    if (timed_out)
                        return;
                }
                return;
            }
            if (expired()) {
                unexplored = std::numeric_limits<double>::infinity();
                request_stop();
                return;
            }
            for (int candidate : characters[index]) {
                chosen.push_back(candidate);
                ++output.stats.member_nodes;
                choose_members(index + 1);
                chosen.pop_back();
                if (timed_out)
                    return;
            }
            choose_members(index + 1);
        };
        choose_members(0);
    }

    output.proven = !timed_out;
    if (timed_out) {
        if (std::isfinite(unexplored)) {
            output.bound = unexplored;
            output.has_bound = true;
        } else {
            output.has_bound = false;
        }
    }
    output.stats.elapsed_ms =
        std::chrono::duration<double, std::milli>(clock::now() - started).count();
    return output;
}

std::string criterion_key(const std::string &criterion) {
    if (criterion == "max" || criterion == "best-ap" || criterion == "theoretical_score")
        return "max";
    if (criterion == "min" || criterion == "worst-ap")
        return "min";
    return "mean";
}

double order_key(const OrderScores &scores, const std::string &criterion) {
    if (criterion == "max")
        return scores.max;
    if (criterion == "min")
        return scores.min;
    return scores.mean;
}

struct WarmStartResult {
    std::vector<SearchHit> hits;
    int64_t candidates = 0;
    int64_t exact = 0;
};

WarmStartResult run_gekisou_warm_start(
    const EngineMaster &master, const PlayerState &player, const std::vector<MemberState> &members,
    const std::vector<SnapState> &snaps, const MusicView *music, const GekisoChart &chart,
    const PrecomputedProbPower &pre_power, const std::vector<SlotSkill> &slot_skill_table,
    const std::vector<int> &snap_skill_class, const SearchConstraints &constraints,
    bool allow_empty_snaps, int eff_k, double budget_ms,
    const std::function<SearchExact(const Team &, const double *, const std::vector<double> *)>
        &eval_fn,
    const std::vector<double> *gk_sup_proxy = nullptr) {
    using clock = std::chrono::steady_clock;
    const auto ws_start = clock::now();
    const auto ws_deadline =
        ws_start + std::chrono::duration_cast<clock::duration>(
                       std::chrono::duration<double, std::milli>(std::max(1.0, budget_ms)));
    auto ws_expired = [&]() { return clock::now() >= ws_deadline; };

    WarmStartResult out;
    const int n = static_cast<int>(members.size());
    const int s = static_cast<int>(snaps.size());
    const int width = s + 1;
    if (n < 5)
        return out;

    std::vector<char> excluded_member(static_cast<size_t>(n), 0);
    for (int idx : constraints.excluded_members)
        if (idx >= 0 && idx < n)
            excluded_member[static_cast<size_t>(idx)] = 1;
    std::vector<char> excluded_snap(static_cast<size_t>(s), 0);
    for (int idx : constraints.excluded_snaps)
        if (idx >= 0 && idx < s)
            excluded_snap[static_cast<size_t>(idx)] = 1;
    std::vector<char> required_member(static_cast<size_t>(n), 0);
    std::vector<int> req_member_list;
    for (int idx : constraints.required_members) {
        if (idx >= 0 && idx < n && !required_member[static_cast<size_t>(idx)]) {
            required_member[static_cast<size_t>(idx)] = 1;
            req_member_list.push_back(idx);
        }
    }
    std::set<int> required_snap;
    for (int idx : constraints.required_snaps)
        if (idx >= 0 && idx < s)
            required_snap.insert(idx);
    if (req_member_list.size() > 5 || required_snap.size() > 5)
        return out;

    const bool use_pre = pre_power.valid;
    const bool can_pass_power =
        !use_pre || pre_power.round_mode != PrecomputedProbPower::RoundMode::None;
    std::vector<SlotBase> bases(static_cast<size_t>(n));
    std::vector<double> fixed_power(static_cast<size_t>(n), 0.0);
    for (int i = 0; i < n; ++i) {
        if (use_pre) {
            fixed_power[static_cast<size_t>(i)] =
                pre_power.member_fixed_power(members[static_cast<size_t>(i)]);
        } else {
            bases[static_cast<size_t>(i)] =
                slot_base(master, player, members[static_cast<size_t>(i)], music);
            fixed_power[static_cast<size_t>(i)] =
                static_cast<double>(bases[static_cast<size_t>(i)].fixed_points);
        }
    }

    std::vector<char> allowed_snap(static_cast<size_t>(s), 0);
    for (int j = 0; j < s; ++j)
        if (!excluded_snap[static_cast<size_t>(j)] && !constraints.no_snaps)
            allowed_snap[static_cast<size_t>(j)] = 1;
    for (int req : required_snap)
        if (!allowed_snap[static_cast<size_t>(req)])
            return out;

    std::vector<double> snap_power(static_cast<size_t>(n * width), 0.0);
    std::vector<double> best_snap_power(static_cast<size_t>(n), 0.0);
    std::vector<double> skill_proxy(static_cast<size_t>(n), 0.0);
    std::vector<double> best_gk_sup_proxy(static_cast<size_t>(n), 0.0);
    std::array<double, 7> judge_share{};
    if (!chart.judgements.empty()) {
        for (int8_t j : chart.judgements)
            if (j >= 0 && j < 7)
                judge_share[static_cast<size_t>(j)] += 1.0;
        const double inv = 1.0 / static_cast<double>(chart.judgements.size());
        for (double &v : judge_share)
            v *= inv;
    }
    auto slot_skill_proxy = [&](const SlotSkill &sk) -> double {
        double v = 0.0;
        for (const auto &eff : sk.effects) {
            if (eff.delta <= 0 || eff.seconds <= 0.0f)
                continue;
            if (eff.gate.kind == 1 && !life_gate_matches(eff.gate, master.live.life_base))
                continue;
            double weight = 1.0;
            if (eff.type == 2004) {
                weight = 0.0;
                for (int32_t j : eff.judgements)
                    if (j >= 0 && j < 7)
                        weight += judge_share[static_cast<size_t>(j)];
            }
            if (weight > 0.0)
                v += static_cast<double>(eff.delta) * weight *
                     (static_cast<double>(eff.seconds) +
                      static_cast<double>(sk.extension_ms) / 1000.0);
        }
        return v;
    };

    struct WsClassGroup {
        int cls = 0;
        std::vector<int> snaps;
        double max_power = -std::numeric_limits<double>::infinity();
        double max_rank = -std::numeric_limits<double>::infinity();
    };
    std::vector<std::vector<int>> top_all_snaps(static_cast<size_t>(n));
    std::vector<std::vector<WsClassGroup>> member_classes(static_cast<size_t>(n));
    std::vector<double> snap_rank_val(static_cast<size_t>(width), 0.0);

    for (int i = 0; i < n; ++i) {
        std::vector<int> opt;
        for (int j = 0; j < s; ++j) {
            if (!allowed_snap[static_cast<size_t>(j)])
                continue;
            double sp = use_pre
                            ? pre_power.snap_add_power(members[static_cast<size_t>(i)],
                                                       &snaps[static_cast<size_t>(j)])
                            : static_cast<double>(snap_points(master, bases[static_cast<size_t>(i)],
                                                              members[static_cast<size_t>(i)],
                                                              &snaps[static_cast<size_t>(j)]));
            snap_power[static_cast<size_t>(i * width + j)] = sp;
            best_snap_power[static_cast<size_t>(i)] =
                std::max(best_snap_power[static_cast<size_t>(i)], sp);
            const double gp =
                gk_sup_proxy ? (*gk_sup_proxy)[static_cast<size_t>(i * width + j)] : 0.0;
            const double sv =
                slot_skill_proxy(slot_skill_table[static_cast<size_t>(i * width + j)]);
            best_gk_sup_proxy[static_cast<size_t>(i)] =
                std::max(best_gk_sup_proxy[static_cast<size_t>(i)], gp);
            skill_proxy[static_cast<size_t>(i)] =
                std::max(skill_proxy[static_cast<size_t>(i)], sv + gp * 10.0);
            snap_rank_val[static_cast<size_t>(j)] = sp + gp * 3.0 + sv * 0.05;
            opt.push_back(j);
        }
        if (allow_empty_snaps || constraints.no_snaps) {
            opt.push_back(-1);
            const double sv =
                slot_skill_proxy(slot_skill_table[static_cast<size_t>(i * width + s)]);
            skill_proxy[static_cast<size_t>(i)] =
                std::max(skill_proxy[static_cast<size_t>(i)], sv);
            snap_rank_val[static_cast<size_t>(s)] =
                snap_power[static_cast<size_t>(i * width + s)] + sv * 0.05;
        }
        std::sort(opt.begin(), opt.end(), [&](int a, int b) {
            const int ca = a < 0 ? s : a;
            const int cb = b < 0 ? s : b;
            const double pa = snap_power[static_cast<size_t>(i * width + ca)];
            const double pb = snap_power[static_cast<size_t>(i * width + cb)];
            if (pa != pb)
                return pa > pb;
            return a < b;
        });
        int nonreq_all = 0;
        std::unordered_map<int, size_t> cls_to_idx;
        std::unordered_map<int, int> cls_nonreq;
        for (int snap : opt) {
            const bool is_req = snap >= 0 && required_snap.count(snap) > 0;
            if (is_req || nonreq_all < 5) {
                top_all_snaps[static_cast<size_t>(i)].push_back(snap);
                if (!is_req)
                    ++nonreq_all;
            }
            const int col = snap < 0 ? s : snap;
            const int cls = snap_skill_class[static_cast<size_t>(i * width + col)];
            if (is_req || cls_nonreq[cls] < 5) {
                if (!is_req)
                    ++cls_nonreq[cls];
                const double p = snap_power[static_cast<size_t>(i * width + col)];
                const double rk = snap_rank_val[static_cast<size_t>(col)];
                auto it = cls_to_idx.find(cls);
                if (it == cls_to_idx.end()) {
                    cls_to_idx[cls] = member_classes[static_cast<size_t>(i)].size();
                    member_classes[static_cast<size_t>(i)].push_back({cls, {snap}, p, rk});
                } else {
                    auto &grp = member_classes[static_cast<size_t>(i)][it->second];
                    grp.snaps.push_back(snap);
                    grp.max_power = std::max(grp.max_power, p);
                    grp.max_rank = std::max(grp.max_rank, rk);
                }
            }
        }
        // Union top-5 power with top-5 mission-active skill snaps so Phase 1/2 never miss
        // high-synergy 2★/3★ snapshots behind higher-power inactive 4★ snapshots.
        std::vector<int> opt_by_rank = opt;
        std::sort(opt_by_rank.begin(), opt_by_rank.end(), [&](int a, int b) {
            const int ca = a < 0 ? s : a;
            const int cb = b < 0 ? s : b;
            const double ra = snap_rank_val[static_cast<size_t>(ca)];
            const double rb = snap_rank_val[static_cast<size_t>(cb)];
            if (ra != rb)
                return ra > rb;
            return a < b;
        });
        int nonreq_skill = 0;
        auto &tas = top_all_snaps[static_cast<size_t>(i)];
        for (int snap : opt_by_rank) {
            if (nonreq_skill >= 5)
                break;
            if (snap >= 0 && required_snap.count(snap) > 0)
                continue;
            if (std::find(tas.begin(), tas.end(), snap) == tas.end())
                tas.push_back(snap);
            ++nonreq_skill;
        }
        std::sort(member_classes[static_cast<size_t>(i)].begin(),
                  member_classes[static_cast<size_t>(i)].end(),
                  [](const WsClassGroup &a, const WsClassGroup &b) {
                      if (a.max_rank != b.max_rank)
                          return a.max_rank > b.max_rank;
                      if (a.max_power != b.max_power)
                          return a.max_power > b.max_power;
                      return a.cls < b.cls;
                  });
    }

    auto compute_base_powers = [&](const std::array<int, 5> &tm) -> std::array<double, 5> {
        std::array<double, 5> bp{};
        std::vector<MemberState> states;
        states.reserve(5);
        for (int m : tm)
            states.push_back(members[static_cast<size_t>(m)]);
        if (use_pre) {
            auto ld = pre_power.leader_slot_powers(states, 0);
            for (size_t sl = 0; sl < 5; ++sl)
                bp[sl] = fixed_power[static_cast<size_t>(tm[sl])] + ld[sl];
        } else {
            LeaderProfile prof = leader_profile(master, members[static_cast<size_t>(tm[0])]);
            auto pcts = leader_percents(master, prof, states, 0, music);
            for (size_t sl = 0; sl < 5; ++sl) {
                const auto &b = bases[static_cast<size_t>(tm[sl])];
                bp[sl] = static_cast<double>(b.fixed_points) +
                         static_cast<double>(leader_points(b, pcts[sl]));
            }
        }
        return bp;
    };

    std::vector<int> cand_snaps;
    cand_snaps.reserve(static_cast<size_t>(std::max(s, 1)));
    std::vector<char> snap_seen(static_cast<size_t>(std::max(s, 1)), 0);
    std::vector<int8_t> assigned;

    auto match_snaps = [&](const std::array<int, 5> &tm, const std::array<double, 5> &bp,
                           const std::array<const std::vector<int> *, 5> &slot_allowed,
                           std::vector<int> &out_snaps, double &out_total,
                           std::vector<double> &out_slots) -> bool {
        for (int req : required_snap) {
            bool covered = false;
            for (size_t sl = 0; sl < 5; ++sl) {
                if (std::find(slot_allowed[sl]->begin(), slot_allowed[sl]->end(), req) !=
                    slot_allowed[sl]->end()) {
                    covered = true;
                    break;
                }
            }
            if (!covered)
                return false;
        }
        const double base_sum = bp[0] + bp[1] + bp[2] + bp[3] + bp[4];
        cand_snaps.clear();
        std::array<bool, 5> allows_empty{false, false, false, false, false};
        for (size_t sl = 0; sl < 5; ++sl) {
            for (int snap : *slot_allowed[sl]) {
                if (snap < 0) {
                    allows_empty[sl] = true;
                    continue;
                }
                if (!snap_seen[static_cast<size_t>(snap)]) {
                    snap_seen[static_cast<size_t>(snap)] = 1;
                    cand_snaps.push_back(snap);
                }
            }
        }
        for (int snap : cand_snaps)
            snap_seen[static_cast<size_t>(snap)] = 0;

        const size_t num_cands = cand_snaps.size();
        constexpr int kStates = 32;
        constexpr double kNegInf = -std::numeric_limits<double>::infinity();
        std::array<double, kStates> dp{}, next_dp{};
        dp.fill(kNegInf);
        dp[0] = base_sum;
        if (assigned.size() < num_cands * kStates)
            assigned.resize(num_cands * kStates);

        for (size_t ci = 0; ci < num_cands; ++ci) {
            const int snap = cand_snaps[ci];
            const bool is_req = required_snap.count(snap) > 0;
            const size_t off = ci * kStates;
            if (is_req) {
                next_dp.fill(kNegInf);
                std::fill(assigned.begin() + static_cast<ptrdiff_t>(off),
                          assigned.begin() + static_cast<ptrdiff_t>(off + kStates),
                          static_cast<int8_t>(-2));
            } else {
                next_dp = dp;
                for (int mask = 0; mask < kStates; ++mask)
                    assigned[off + static_cast<size_t>(mask)] =
                        (dp[static_cast<size_t>(mask)] > kNegInf) ? -1 : -2;
            }
            uint8_t elig = 0;
            for (size_t sl = 0; sl < 5; ++sl) {
                if (std::find(slot_allowed[sl]->begin(), slot_allowed[sl]->end(), snap) !=
                    slot_allowed[sl]->end())
                    elig |= static_cast<uint8_t>(1u << sl);
            }
            for (int mask = 0; mask < kStates; ++mask) {
                if (dp[static_cast<size_t>(mask)] == kNegInf)
                    continue;
                const uint8_t free_elig = static_cast<uint8_t>(elig & (~mask));
                for (int sl = 0; sl < 5; ++sl) {
                    if (!(free_elig & (1u << sl)))
                        continue;
                    const int target = mask | (1 << sl);
                    const double val =
                        dp[static_cast<size_t>(mask)] +
                        snap_power[static_cast<size_t>(tm[static_cast<size_t>(sl)] * width + snap)];
                    if (val > next_dp[static_cast<size_t>(target)]) {
                        next_dp[static_cast<size_t>(target)] = val;
                        assigned[off + static_cast<size_t>(target)] = static_cast<int8_t>(sl);
                    }
                }
            }
            dp = next_dp;
        }
        int best_mask = -1;
        double best_val = kNegInf;
        for (int mask = 0; mask < kStates; ++mask) {
            if (dp[static_cast<size_t>(mask)] == kNegInf)
                continue;
            bool ok = true;
            double total_p = dp[static_cast<size_t>(mask)];
            for (int sl = 0; sl < 5; ++sl) {
                if (!(mask & (1 << sl))) {
                    if (!allows_empty[static_cast<size_t>(sl)]) {
                        ok = false;
                        break;
                    }
                    total_p +=
                        snap_power[static_cast<size_t>(tm[static_cast<size_t>(sl)] * width + s)];
                }
            }
            if (ok && total_p > best_val) {
                best_val = total_p;
                best_mask = mask;
            }
        }
        if (best_mask < 0)
            return false;
        out_snaps.assign(5, -1);
        int cur_mask = best_mask;
        for (int ci = static_cast<int>(num_cands) - 1; ci >= 0; --ci) {
            const int8_t sl =
                assigned[static_cast<size_t>(ci) * kStates + static_cast<size_t>(cur_mask)];
            if (sl >= 0) {
                out_snaps[static_cast<size_t>(sl)] = cand_snaps[static_cast<size_t>(ci)];
                cur_mask ^= (1 << sl);
            }
        }
        out_total = best_val;
        out_slots.resize(5);
        for (size_t sl = 0; sl < 5; ++sl) {
            const int col = out_snaps[sl] < 0 ? s : out_snaps[sl];
            out_slots[sl] = bp[sl] + snap_power[static_cast<size_t>(tm[sl] * width + col)];
        }
        return true;
    };

    auto record_hit = [&](const Team &team, SearchExact &&ex) -> bool {
        const std::string sk = team_set_key(team, members);
        size_t existing = out.hits.size();
        for (size_t i = 0; i < out.hits.size(); ++i) {
            if (out.hits[i].set_key == sk) {
                existing = i;
                break;
            }
        }
        if (existing < out.hits.size() && out.hits[existing].key >= ex.key)
            return false;
        const bool enters = existing < out.hits.size() ||
                            static_cast<int>(out.hits.size()) < eff_k ||
                            ex.key > out.hits.back().key;
        if (!enters)
            return false;
        SearchHit hit;
        hit.team = team;
        hit.set_key = sk;
        hit.power = ex.power;
        hit.slot_powers = std::move(ex.slot_powers);
        hit.totals = {ex.power, 0.0, 0.0, 0.0};
        hit.key = ex.key;
        hit.detail = std::move(ex.detail);
        if (existing < out.hits.size())
            out.hits.erase(out.hits.begin() + static_cast<ptrdiff_t>(existing));
        size_t at = out.hits.size();
        while (at > 0 && out.hits[at - 1].key < hit.key)
            --at;
        out.hits.insert(out.hits.begin() + static_cast<ptrdiff_t>(at), std::move(hit));
        if (static_cast<int>(out.hits.size()) > eff_k)
            out.hits.resize(static_cast<size_t>(eff_k));
        return true;
    };

    struct EvalAttempt {
        bool valid = false;
        double key = -std::numeric_limits<double>::infinity();
        Team team;
        std::array<double, 5> bp{};
        bool entered_topk = false;
    };

    auto eval_team_fast = [&](const std::array<int, 5> &tm) -> EvalAttempt {
        EvalAttempt res;
        res.bp = compute_base_powers(tm);
        std::array<const std::vector<int> *, 5> allowed{};
        for (size_t sl = 0; sl < 5; ++sl)
            allowed[sl] = &top_all_snaps[static_cast<size_t>(tm[sl])];
        double tot_p = 0.0;
        std::vector<double> slot_p;
        std::vector<int> matched;
        if (!match_snaps(tm, res.bp, allowed, matched, tot_p, slot_p))
            return res;
        res.team.members.assign(tm.begin(), tm.end());
        res.team.snaps = std::move(matched);
        ++out.candidates;
        SearchExact ex = can_pass_power ? eval_fn(res.team, &tot_p, &slot_p)
                                        : eval_fn(res.team, nullptr, nullptr);
        ++out.exact;
        res.valid = true;
        res.key = ex.key;
        res.entered_topk = record_hit(res.team, std::move(ex));
        return res;
    };

    auto optimize_snaps_1opt = [&](const std::array<int, 5> &tm, const std::array<double, 5> &bp,
                                   Team &cur_team, double &cur_key) {
        std::array<size_t, 5> cls_idx{};
        for (size_t sl = 0; sl < 5; ++sl) {
            const int m = tm[sl];
            const int col = cur_team.snaps[sl] < 0 ? s : cur_team.snaps[sl];
            const int target_cls = snap_skill_class[static_cast<size_t>(m * width + col)];
            const auto &mcls = member_classes[static_cast<size_t>(m)];
            for (size_t ci = 0; ci < mcls.size(); ++ci) {
                if (mcls[ci].cls == target_cls) {
                    cls_idx[sl] = ci;
                    break;
                }
            }
        }
        std::vector<int> matched;
        std::vector<double> slot_p;
        for (int pass = 0; pass < 2; ++pass) {
            bool improved = false;
            for (size_t sl = 0; sl < 5; ++sl) {
                if (ws_expired())
                    return;
                const auto &mcls = member_classes[static_cast<size_t>(tm[sl])];
                if (mcls.size() <= 1)
                    continue;
                size_t best_ci = cls_idx[sl];
                for (size_t ci = 0; ci < mcls.size(); ++ci) {
                    if (ci == cls_idx[sl])
                        continue;
                    if (ws_expired())
                        return;
                    std::array<const std::vector<int> *, 5> allowed{};
                    for (size_t r = 0; r < 5; ++r) {
                        const size_t use_ci = (r == sl) ? ci : cls_idx[r];
                        allowed[r] = &member_classes[static_cast<size_t>(tm[r])][use_ci].snaps;
                    }
                    double tot_p = 0.0;
                    if (!match_snaps(tm, bp, allowed, matched, tot_p, slot_p))
                        continue;
                    Team cand;
                    cand.members.assign(tm.begin(), tm.end());
                    cand.snaps = matched;
                    ++out.candidates;
                    SearchExact ex = can_pass_power ? eval_fn(cand, &tot_p, &slot_p)
                                                    : eval_fn(cand, nullptr, nullptr);
                    ++out.exact;
                    const double val = ex.key;
                    record_hit(cand, std::move(ex));
                    if (val > cur_key) {
                        cur_key = val;
                        cur_team = std::move(cand);
                        best_ci = ci;
                        improved = true;
                    }
                }
                cls_idx[sl] = best_ci;
            }
            if (!improved)
                break;
        }
        // Fast 2-opt pass: swap assigned snapshots across slot pairs (a, b) and probe top-2
        // alternate class pairs to capture coupled gekiso_support_skill / 5000 synergies.
        for (size_t a = 0; a < 5 && !ws_expired(); ++a) {
            for (size_t b = a + 1; b < 5 && !ws_expired(); ++b) {
                const int sa = cur_team.snaps[a];
                const int sb = cur_team.snaps[b];
                if (sa == sb)
                    continue;
                if ((sa < 0 || sb < 0) && !allow_empty_snaps && !constraints.no_snaps)
                    continue;
                std::vector<int> swapped = cur_team.snaps;
                std::swap(swapped[a], swapped[b]);
                double tot_p = 0.0;
                std::vector<double> sp(5, 0.0);
                for (size_t r = 0; r < 5; ++r) {
                    const int col = swapped[r] < 0 ? s : swapped[r];
                    sp[r] = bp[r] + snap_power[static_cast<size_t>(tm[r] * width + col)];
                    tot_p += sp[r];
                }
                Team cand;
                cand.members.assign(tm.begin(), tm.end());
                cand.snaps = std::move(swapped);
                ++out.candidates;
                SearchExact ex = can_pass_power ? eval_fn(cand, &tot_p, &sp)
                                                : eval_fn(cand, nullptr, nullptr);
                ++out.exact;
                const double val = ex.key;
                record_hit(cand, std::move(ex));
                if (val > cur_key) {
                    cur_key = val;
                    cur_team = std::move(cand);
                    for (size_t r : {a, b}) {
                        const int col = cur_team.snaps[r] < 0 ? s : cur_team.snaps[r];
                        const int target_cls = snap_skill_class[static_cast<size_t>(tm[r] * width + col)];
                        const auto &mcls = member_classes[static_cast<size_t>(tm[r])];
                        for (size_t ci = 0; ci < mcls.size(); ++ci)
                            if (mcls[ci].cls == target_cls) {
                                cls_idx[r] = ci;
                                break;
                            }
                    }
                }
            }
        }
        for (size_t a = 0; a < 5 && !ws_expired(); ++a) {
            const auto &ma = member_classes[static_cast<size_t>(tm[a])];
            if (ma.size() <= 1)
                continue;
            for (size_t b = a + 1; b < 5 && !ws_expired(); ++b) {
                const auto &mb = member_classes[static_cast<size_t>(tm[b])];
                if (mb.size() <= 1)
                    continue;
                int tried_a = 0;
                for (size_t ca = 0; ca < ma.size() && tried_a < 2 && !ws_expired(); ++ca) {
                    if (ca == cls_idx[a])
                        continue;
                    ++tried_a;
                    int tried_b = 0;
                    for (size_t cb = 0; cb < mb.size() && tried_b < 2 && !ws_expired(); ++cb) {
                        if (cb == cls_idx[b])
                            continue;
                        ++tried_b;
                        std::array<const std::vector<int> *, 5> allowed{};
                        for (size_t r = 0; r < 5; ++r) {
                            const size_t use_ci = (r == a) ? ca : ((r == b) ? cb : cls_idx[r]);
                            allowed[r] = &member_classes[static_cast<size_t>(tm[r])][use_ci].snaps;
                        }
                        double tot_p = 0.0;
                        if (!match_snaps(tm, bp, allowed, matched, tot_p, slot_p))
                            continue;
                        Team cand;
                        cand.members.assign(tm.begin(), tm.end());
                        cand.snaps = matched;
                        ++out.candidates;
                        SearchExact ex = can_pass_power ? eval_fn(cand, &tot_p, &slot_p)
                                                        : eval_fn(cand, nullptr, nullptr);
                        ++out.exact;
                        const double val = ex.key;
                        record_hit(cand, std::move(ex));
                        if (val > cur_key) {
                            cur_key = val;
                            cur_team = std::move(cand);
                            cls_idx[a] = ca;
                            cls_idx[b] = cb;
                        }
                    }
                }
            }
        }
    };

    // Valid leaders filtered by required-member character conflict.
    std::vector<int> leaders;
    for (int i = 0; i < n; ++i) {
        if (excluded_member[static_cast<size_t>(i)] ||
            (constraints.leader.has_value() && *constraints.leader != i))
            continue;
        const int32_t lc = members[static_cast<size_t>(i)].card.character_id;
        bool conflict = false;
        for (int req : req_member_list) {
            if (req != i && members[static_cast<size_t>(req)].card.character_id == lc) {
                conflict = true;
                break;
            }
        }
        if (!conflict)
            leaders.push_back(i);
    }
    if (leaders.empty())
        return out;

    auto leader_target_match = [&](const MemberState &lm, const MemberState &cand) -> bool {
        if (use_pre) {
            auto cmit = pre_power.cat_members.find(lm.card.id);
            int32_t lsid =
                (cmit != pre_power.cat_members.end() && cmit->second.leader_skill.has_value())
                    ? *cmit->second.leader_skill
                    : lm.card.leader_skill_id;
            auto lsit = pre_power.leader_skills.find(lsid);
            if (lsit == pre_power.leader_skills.end())
                return false;
            int32_t lv = lm.leader_skill_level > 0 ? lm.leader_skill_level : 5;
            for (const auto &eff : lsit->second) {
                if (eff.level != 0 && eff.level != lv)
                    continue;
                if (!eff.targets.empty() && pre_power.match_cat_targets(cand, eff.targets))
                    return true;
                if (!eff.cumulative_targets.empty() &&
                    pre_power.match_cat_targets(cand, eff.cumulative_targets))
                    return true;
            }
            return false;
        }
        LeaderProfile prof = leader_profile(master, lm);
        for (const auto &eff : prof.effects) {
            if (!eff.target_ids.empty() && matches_targets(master, cand, eff.target_ids))
                return true;
        }
        return false;
    };

    // Score leaders via multi-probe power estimate respecting required_members and
    // band/type/distinct-band/distinct-type/target synergy teams.
    std::vector<double> lscore(static_cast<size_t>(n), 0.0);
    for (int l : leaders) {
        const MemberState &lm = members[static_cast<size_t>(l)];
        double est = fixed_power[static_cast<size_t>(l)] + best_snap_power[static_cast<size_t>(l)];
        std::vector<int> req_mates;
        std::unordered_set<int32_t> req_chars{lm.card.character_id};
        bool req_ok = true;
        for (int req : req_member_list) {
            if (req == l)
                continue;
            if (!req_chars.insert(members[static_cast<size_t>(req)].card.character_id).second) {
                req_ok = false;
                break;
            }
            req_mates.push_back(req);
        }
        if (!req_ok || req_mates.size() > 4) {
            lscore[static_cast<size_t>(l)] = est;
            continue;
        }
        const size_t need = 4 - req_mates.size();
        std::map<int32_t, int> best_by_char;
        for (int m = 0; m < n; ++m) {
            if (m == l || excluded_member[static_cast<size_t>(m)])
                continue;
            const int32_t ch = members[static_cast<size_t>(m)].card.character_id;
            if (req_chars.count(ch))
                continue;
            const double pm =
                fixed_power[static_cast<size_t>(m)] + best_snap_power[static_cast<size_t>(m)];
            auto it = best_by_char.find(ch);
            if (it == best_by_char.end() ||
                pm > fixed_power[static_cast<size_t>(it->second)] +
                         best_snap_power[static_cast<size_t>(it->second)])
                best_by_char[ch] = m;
        }
        std::vector<int> mates;
        for (const auto &[_, m] : best_by_char)
            mates.push_back(m);
        std::sort(mates.begin(), mates.end(), [&](int a, int b) {
            return fixed_power[static_cast<size_t>(a)] + best_snap_power[static_cast<size_t>(a)] >
                   fixed_power[static_cast<size_t>(b)] + best_snap_power[static_cast<size_t>(b)];
        });
        auto probe = [&](const std::array<int, 5> &tm) -> double {
            auto bp = compute_base_powers(tm);
            double sum = 0.0;
            for (size_t sl = 0; sl < 5; ++sl)
                sum += bp[sl] + best_snap_power[static_cast<size_t>(tm[sl])];
            return sum;
        };
        auto try_probe = [&](const std::vector<int> &pool) {
            std::array<int, 5> tm{};
            size_t pos = 0;
            tm[pos++] = l;
            for (int rm : req_mates)
                tm[pos++] = rm;
            for (size_t i = 0; i < pool.size() && pos < 5; ++i)
                tm[pos++] = pool[i];
            if (pos == 5)
                est = std::max(est, probe(tm));
        };
        if (mates.size() >= need) {
            try_probe(mates);
            std::vector<int> sb, st, tm_match, db, dt;
            std::unordered_set<int32_t> seen_bands{lm.card.band_id};
            std::unordered_set<int32_t> seen_types{lm.card.card_type};
            for (int rm : req_mates) {
                seen_bands.insert(members[static_cast<size_t>(rm)].card.band_id);
                seen_types.insert(members[static_cast<size_t>(rm)].card.card_type);
            }
            for (int m : mates) {
                const auto &mc = members[static_cast<size_t>(m)];
                if (mc.card.band_id == lm.card.band_id)
                    sb.push_back(m);
                if (mc.card.card_type == lm.card.card_type)
                    st.push_back(m);
                if (leader_target_match(lm, mc))
                    tm_match.push_back(m);
                if (seen_bands.insert(mc.card.band_id).second)
                    db.push_back(m);
                if (seen_types.insert(mc.card.card_type).second)
                    dt.push_back(m);
            }
            if (sb.size() >= need)
                try_probe(sb);
            if (st.size() >= need)
                try_probe(st);
            if (tm_match.size() >= need)
                try_probe(tm_match);
            auto fill_pool = [&](std::vector<int> &pref) {
                for (int m : mates) {
                    if (pref.size() >= need)
                        break;
                    if (std::find(pref.begin(), pref.end(), m) == pref.end())
                        pref.push_back(m);
                }
                if (pref.size() >= need)
                    try_probe(pref);
            };
            if (!db.empty())
                fill_pool(db);
            if (!dt.empty())
                fill_pool(dt);
        }
        lscore[static_cast<size_t>(l)] = est;
    }
    std::sort(leaders.begin(), leaders.end(), [&](int a, int b) {
        if (lscore[static_cast<size_t>(a)] != lscore[static_cast<size_t>(b)])
            return lscore[static_cast<size_t>(a)] > lscore[static_cast<size_t>(b)];
        return a < b;
    });

    std::unordered_set<int32_t> active_missions(chart.setup.missions.begin(),
                                                chart.setup.missions.end());
    auto build_greedy_team = [&](int l, int strategy, std::array<int, 5> &tm_out) -> bool {
        std::vector<int> picked;
        std::unordered_set<int32_t> used_chars;
        picked.push_back(l);
        used_chars.insert(members[static_cast<size_t>(l)].card.character_id);
        for (int req : req_member_list) {
            if (req == l)
                continue;
            const int32_t ch = members[static_cast<size_t>(req)].card.character_id;
            if (!used_chars.insert(ch).second)
                return false;
            picked.push_back(req);
        }
        if (picked.size() > 5)
            return false;
        const MemberState &lm = members[static_cast<size_t>(l)];
        std::vector<int> pool;
        for (int m = 0; m < n; ++m) {
            if (excluded_member[static_cast<size_t>(m)] ||
                used_chars.count(members[static_cast<size_t>(m)].card.character_id))
                continue;
            pool.push_back(m);
        }
        auto rank_val = [&](int m) -> double {
            double v =
                fixed_power[static_cast<size_t>(m)] + best_snap_power[static_cast<size_t>(m)];
            const auto &mc = members[static_cast<size_t>(m)];
            if (strategy == 1 && mc.card.band_id == lm.card.band_id)
                v += 1e7;
            else if (strategy == 2 && mc.card.card_type == lm.card.card_type)
                v += 1e7;
            else if (strategy == 3 && (mc.gekiso_mission_type == kMAll ||
                                       active_missions.count(mc.gekiso_mission_type)))
                v += 1e7;
            else if (strategy == 4)
                v += skill_proxy[static_cast<size_t>(m)] * 0.05;
            else if (strategy == 7 && leader_target_match(lm, mc))
                v += 1e7;
            return v;
        };
        std::sort(pool.begin(), pool.end(), [&](int a, int b) {
            const double va = rank_val(a);
            const double vb = rank_val(b);
            if (va != vb)
                return va > vb;
            return a < b;
        });
        if (strategy == 5 || strategy == 6) {
            std::unordered_set<int32_t> seen_attr;
            for (int p : picked) {
                const auto &pc = members[static_cast<size_t>(p)].card;
                seen_attr.insert(strategy == 5 ? pc.band_id : pc.card_type);
            }
            for (int m : pool) {
                if (picked.size() == 5)
                    break;
                const auto &mc = members[static_cast<size_t>(m)].card;
                int32_t ch = mc.character_id;
                if (used_chars.count(ch))
                    continue;
                int32_t attr = (strategy == 5) ? mc.band_id : mc.card_type;
                if (seen_attr.insert(attr).second) {
                    used_chars.insert(ch);
                    picked.push_back(m);
                }
            }
        }
        for (int m : pool) {
            if (picked.size() == 5)
                break;
            const int32_t ch = members[static_cast<size_t>(m)].card.character_id;
            if (used_chars.insert(ch).second)
                picked.push_back(m);
        }
        if (picked.size() != 5)
            return false;
        for (size_t i = 0; i < 5; ++i)
            tm_out[i] = picked[i];
        return true;
    };

    auto canon_order_key = [](std::array<int, 5> tm) -> std::array<int, 5> {
        std::sort(tm.begin() + 1, tm.end());
        return tm;
    };
    std::set<std::array<int, 5>> seen_orders;

    const auto phase1_deadline =
        ws_start + std::chrono::duration_cast<clock::duration>(
                       std::chrono::duration<double, std::milli>(std::max(1.0, budget_ms * 0.15)));
    const auto phase2_deadline =
        ws_start + std::chrono::duration_cast<clock::duration>(
                       std::chrono::duration<double, std::milli>(std::max(1.0, budget_ms * 0.45)));

    // Phase 1: fast breadth across top leaders x strategies (1 eval each) to populate Top-K sets.
    const size_t max_seed_leaders = std::min<size_t>(leaders.size(), 32);
    for (size_t li = 0; li < max_seed_leaders && clock::now() < phase1_deadline; ++li) {
        const int l = leaders[li];
        for (int strat = 0; strat < 8 && clock::now() < phase1_deadline; ++strat) {
            std::array<int, 5> tm{};
            if (!build_greedy_team(l, strat, tm))
                continue;
            const auto ck = canon_order_key(tm);
            if (!seen_orders.insert(ck).second)
                continue;
            (void)eval_team_fast(tm);
        }
    }

    // Phase 2: 1-opt member swaps & leader rotation (fast eval) to diversify & improve member sets.
    std::vector<int> all_valid_members;
    for (int m = 0; m < n; ++m)
        if (!excluded_member[static_cast<size_t>(m)])
            all_valid_members.push_back(m);
    std::sort(all_valid_members.begin(), all_valid_members.end(), [&](int a, int b) {
        return fixed_power[static_cast<size_t>(a)] + best_snap_power[static_cast<size_t>(a)] >
               fixed_power[static_cast<size_t>(b)] + best_snap_power[static_cast<size_t>(b)];
    });

    const size_t seeds_to_swap =
        std::min<size_t>(out.hits.size(), static_cast<size_t>(std::max(eff_k, 6)));
    std::vector<Team> initial_seeds;
    initial_seeds.reserve(seeds_to_swap);
    for (size_t i = 0; i < seeds_to_swap; ++i)
        initial_seeds.push_back(out.hits[i].team);

    for (const Team &seed_team : initial_seeds) {
        if (clock::now() >= phase2_deadline)
            break;
        std::array<int, 5> cur_tm{};
        for (size_t i = 0; i < 5; ++i)
            cur_tm[i] = seed_team.members[i];
        const std::string seed_sk = team_set_key(seed_team, members);
        double best_k = -std::numeric_limits<double>::infinity();
        for (const auto &h : out.hits) {
            if (h.set_key == seed_sk) {
                best_k = h.key;
                break;
            }
        }
        for (int round = 0; round < 2 && clock::now() < phase2_deadline; ++round) {
            bool any_improved = false;
            if (!constraints.leader.has_value()) {
                for (size_t sl = 1; sl < 5 && clock::now() < phase2_deadline; ++sl) {
                    std::array<int, 5> rot = cur_tm;
                    std::swap(rot[0], rot[sl]);
                    if (!seen_orders.insert(canon_order_key(rot)).second)
                        continue;
                    EvalAttempt att = eval_team_fast(rot);
                    if (att.valid && att.key > best_k) {
                        best_k = att.key;
                        cur_tm = rot;
                        any_improved = true;
                    }
                }
            }
            for (size_t sl = 0; sl < 5 && clock::now() < phase2_deadline; ++sl) {
                if (sl == 0 && constraints.leader.has_value())
                    continue;
                if (required_member[static_cast<size_t>(cur_tm[sl])])
                    continue;
                std::unordered_set<int32_t> other_chars;
                for (size_t r = 0; r < 5; ++r)
                    if (r != sl)
                        other_chars.insert(
                            members[static_cast<size_t>(cur_tm[r])].card.character_id);
                const MemberState &lm = members[static_cast<size_t>(cur_tm[0])];
                std::vector<int> cands;
                cands.reserve(24);
                for (int m : all_valid_members) {
                    if (m == cur_tm[sl])
                        continue;
                    if (other_chars.count(members[static_cast<size_t>(m)].card.character_id))
                        continue;
                    cands.push_back(m);
                }
                std::sort(cands.begin(), cands.end(), [&](int a, int b) {
                    auto score_c = [&](int m) {
                        double sc = fixed_power[static_cast<size_t>(m)] +
                                    best_snap_power[static_cast<size_t>(m)] +
                                    skill_proxy[static_cast<size_t>(m)] * 0.02;
                        const auto &mc = members[static_cast<size_t>(m)];
                        if (sl > 0 && mc.card.band_id == lm.card.band_id)
                            sc += 15000.0;
                        if (sl > 0 && mc.card.card_type == lm.card.card_type)
                            sc += 15000.0;
                        if (mc.gekiso_mission_type == kMAll ||
                            active_missions.count(mc.gekiso_mission_type))
                            sc += 10000.0;
                        sc += best_gk_sup_proxy[static_cast<size_t>(m)] * 2.0;
                        return sc;
                    };
                    return score_c(a) > score_c(b);
                });
                const size_t try_lim = std::min<size_t>(cands.size(), 12);
                for (size_t ci = 0; ci < try_lim && clock::now() < phase2_deadline; ++ci) {
                    std::array<int, 5> next_tm = cur_tm;
                    next_tm[sl] = cands[ci];
                    if (!seen_orders.insert(canon_order_key(next_tm)).second)
                        continue;
                    EvalAttempt att = eval_team_fast(next_tm);
                    if (att.valid && att.key > best_k) {
                        best_k = att.key;
                        cur_tm = next_tm;
                        any_improved = true;
                    }
                }
            }
            if (!any_improved)
                break;
        }
    }

    // Phase 3: snapshot 1-opt skill-class coordinate ascent on top distinct member sets.
    const size_t polish_count =
        std::min<size_t>(out.hits.size(), static_cast<size_t>(std::max(eff_k, 5)));
    std::vector<Team> polish_teams;
    std::vector<double> polish_keys;
    polish_teams.reserve(polish_count);
    polish_keys.reserve(polish_count);
    for (size_t i = 0; i < polish_count; ++i) {
        polish_teams.push_back(out.hits[i].team);
        polish_keys.push_back(out.hits[i].key);
    }
    for (size_t i = 0; i < polish_teams.size() && !ws_expired(); ++i) {
        std::array<int, 5> tm{};
        for (size_t sl = 0; sl < 5; ++sl)
            tm[sl] = polish_teams[i].members[sl];
        auto bp = compute_base_powers(tm);
        optimize_snaps_1opt(tm, bp, polish_teams[i], polish_keys[i]);
    }

    return out;
}

SearchOutput gekiso_search(const EngineMaster &master, const PlayerState &player,
                           const std::vector<MemberState> &members,
                           const std::vector<SnapState> &snaps, const MusicView *music,
                           const GekisoChart &chart, const std::vector<int32_t> &seeds,
                           const std::string &criterion, const SearchConstraints &constraints,
                           int k, double time_limit_ms, const Json *prob, bool allow_empty_snaps,
                           bool is_oracle) {
    using clock = std::chrono::steady_clock;
    const auto search_started = clock::now();
    PrecomputedProbPower pre_power(prob);

    const size_t n = members.size();
    const size_t s = snaps.size();
    const size_t width = s + 1;

    std::vector<SlotSkill> slot_skill_table(n * width);
    std::vector<char> has_gk_skill(n, 0);
    for (size_t i = 0; i < n; ++i) {
        has_gk_skill[i] = (members[i].card.gekiso_skill_id != 0 &&
                           master.gekiso_skills.count(members[i].card.gekiso_skill_id))
                              ? 1
                              : 0;
        for (size_t j = 0; j < s; ++j)
            slot_skill_table[i * width + j] =
                resolve_slot_skill(master, members[i], &snaps[j], nullptr, music);
        slot_skill_table[i * width + s] =
            resolve_slot_skill(master, members[i], nullptr, nullptr, music);
    }

    const std::unordered_set<int32_t> active_missions(chart.setup.missions.begin(),
                                                      chart.setup.missions.end());
    const int32_t music_type = music ? music->music_type : 0;
    const std::vector<int32_t> empty_bands;
    const std::vector<int32_t> &song_bands = music ? music->song_bands : empty_bands;

    std::vector<Performer> member_perf(n);
    for (size_t i = 0; i < n; ++i)
        member_perf[i] = make_performer(master, members[i], nullptr);

    auto static_group_impossible = [&](int32_t group_id, size_t m_idx) -> bool {
        if (!group_id)
            return false;
        auto git = master.condition_sets.find(group_id);
        if (git == master.condition_sets.end() || git->second.empty())
            return false;
        bool saw_nonempty = false;
        for (const auto &row : git->second) {
            if (row.empty())
                continue;
            saw_nonempty = true;
            bool row_false = false;
            for (int32_t cid : row) {
                auto cit = master.conditions.find(cid);
                if (cit == master.conditions.end())
                    continue;
                const auto &c = cit->second;
                std::optional<bool> known;
                switch (c.type) {
                case 0:
                    break;
                case 8000:
                    known = false;
                    break;
                case 4012: {
                    bool ok = false;
                    for (int32_t tid : c.target_ids)
                        if (auto tit = master.targets.find(tid);
                            tit != master.targets.end() &&
                            tit->second.live_music_type == music_type) {
                            ok = true;
                            break;
                        }
                    known = ok;
                    break;
                }
                case 4013: {
                    bool ok = false;
                    for (int32_t tid : c.target_ids)
                        if (auto tit = master.targets.find(tid);
                            tit != master.targets.end() && tit->second.band_id != 0 &&
                            std::find(song_bands.begin(), song_bands.end(), tit->second.band_id) !=
                                song_bands.end()) {
                            ok = true;
                            break;
                        }
                    known = ok;
                    break;
                }
                case 5000: {
                    bool ok = false;
                    for (int32_t tid : c.target_ids)
                        if (auto tit = master.targets.find(tid);
                            tit != master.targets.end() &&
                            performer_matches(member_perf[m_idx], tit->second)) {
                            ok = true;
                            break;
                        }
                    known = ok;
                    break;
                }
                case 7021:
                    if (!chart.luck)
                        known = false;
                    break;
                default:
                    break;
                }
                if (known.has_value() && !(c.positive ? *known : !*known)) {
                    row_false = true;
                    break;
                }
            }
            if (!row_false)
                return false;
        }
        return saw_nonempty;
    };

    // Mission- and condition-aware gekiso_support_skill signature per (member, snap).
    std::vector<int> member_snap_gk_id(n * width, 0);
    std::vector<double> gk_sup_proxy(n * width, 0.0);
    std::map<std::vector<std::array<int32_t, 3>>, int> gk_sig_map;
    for (size_t i = 0; i < n; ++i) {
        if (!has_gk_skill[i])
            continue;
        for (size_t j = 0; j < s; ++j) {
            std::vector<std::array<int32_t, 3>> active_sig;
            double proxy_val = 0.0;
            for (size_t sl = 0; sl < 2; ++sl) {
                const int32_t sid = snaps[j].card.gekiso_support_skill_ids[sl];
                if (!sid)
                    continue;
                auto sit = master.gekiso_support_skills.find(sid);
                if (sit == master.gekiso_support_skills.end())
                    continue;
                const int32_t mt = sit->second.mission_type;
                if (mt != kMAll && !active_missions.count(mt))
                    continue;
                const int32_t lv = snaps[j].gekiso_skill_levels[sl];
                for (const auto &eff : sit->second.effects) {
                    if (eff.level != lv)
                        continue;
                    if (static_group_impossible(eff.trigger_group, i) ||
                        static_group_impossible(eff.condition_group, i))
                        continue;
                    active_sig.push_back({sid, lv, eff.id});
                    if (eff.value > 0) {
                        const bool use_max =
                            eff.max_value > 0 && (eff.type == 2001 || eff.type == 2003);
                        proxy_val += static_cast<double>(use_max ? eff.max_value : eff.value);
                    }
                }
            }
            gk_sup_proxy[i * width + j] = proxy_val;
            if (active_sig.empty()) {
                member_snap_gk_id[i * width + j] = 0;
                continue;
            }
            std::sort(active_sig.begin(), active_sig.end());
            auto it = gk_sig_map.find(active_sig);
            if (it == gk_sig_map.end()) {
                if (gk_sig_map.size() >= 4095)
                    throw SpecError("激奏应援技能签名种类超过 4095 上限");
                int next_id = static_cast<int>(gk_sig_map.size() + 1);
                it = gk_sig_map.emplace(std::move(active_sig), next_id).first;
            }
            member_snap_gk_id[i * width + j] = it->second;
        }
    }

    std::vector<int> snap_skill_class(n * width, 0);
    for (size_t i = 0; i < n; ++i) {
        std::vector<size_t> rep_cols;
        for (size_t col = 0; col < width; ++col) {
            int gk_id = member_snap_gk_id[i * width + col];
            const SlotSkill &sk = slot_skill_table[i * width + col];
            int assigned = -1;
            for (size_t c_idx = 0; c_idx < rep_cols.size(); ++c_idx) {
                size_t rcol = rep_cols[c_idx];
                int rgk = member_snap_gk_id[i * width + rcol];
                if (gk_id == rgk && equal_slot_skill(sk, slot_skill_table[i * width + rcol])) {
                    assigned = static_cast<int>(c_idx);
                    break;
                }
            }
            if (assigned < 0) {
                assigned = static_cast<int>(rep_cols.size());
                rep_cols.push_back(col);
            }
            snap_skill_class[i * width + col] = assigned;
        }
    }

    const int eff_k = std::max(k, 10);
    auto shared_curve_cache = std::make_shared<SharedCurveCache>();

    struct TeamCtxKey {
        std::array<int, 5> members{};
        uint64_t gk_sup_key = 0;
        bool operator==(const TeamCtxKey &o) const {
            return gk_sup_key == o.gk_sup_key && members == o.members;
        }
    };
    struct TeamCtxKeyHash {
        size_t operator()(const TeamCtxKey &k) const {
            uint64_t h = k.gk_sup_key * 11400714819323198485ull;
            for (int m : k.members)
                h ^= static_cast<uint64_t>(static_cast<uint32_t>(m) + 0x9e3779b9u) + (h << 6) +
                     (h >> 2);
            return static_cast<size_t>(h);
        }
    };

    auto make_evaluator = [&]() {
        auto team_ctx_cache = std::make_shared<
            std::unordered_map<TeamCtxKey, GekisoContext, TeamCtxKeyHash>>();
        team_ctx_cache->reserve(512);
        return [&, team_ctx_cache](const Team &team, const double *pre_total,
                                   const std::vector<double> *pre_slots) -> SearchExact {
            SearchExact result;
            std::vector<SlotSkill> skills;
            skills.reserve(team.members.size());
            TeamCtxKey ctx_key{{-1, -1, -1, -1, -1}, 0};
            for (size_t slot = 0; slot < team.members.size(); ++slot) {
                size_t m_idx = static_cast<size_t>(team.members[slot]);
                size_t col = team.snaps[slot] < 0 ? s : static_cast<size_t>(team.snaps[slot]);
                skills.push_back(slot_skill_table[m_idx * width + col]);
                if (slot < 5)
                    ctx_key.members[slot] = team.members[slot];
                uint64_t eff_gk = static_cast<uint64_t>(member_snap_gk_id[m_idx * width + col]);
                ctx_key.gk_sup_key = (ctx_key.gk_sup_key << 12) | (eff_gk & 0xFFFu);
            }

            auto ctx_it = team_ctx_cache->find(ctx_key);
            if (ctx_it == team_ctx_cache->end()) {
                if (team_ctx_cache->size() >= 4096)
                    team_ctx_cache->clear();
                std::vector<Performer> deck;
                deck.reserve(team.members.size());
                for (size_t slot = 0; slot < team.members.size(); ++slot) {
                    const MemberState &member = members[static_cast<size_t>(team.members[slot])];
                    const SnapState *snap = team.snaps[slot] < 0
                                                ? nullptr
                                                : &snaps[static_cast<size_t>(team.snaps[slot])];
                    deck.push_back(make_performer(master, member, snap));
                }
                ctx_it = team_ctx_cache
                             ->emplace(ctx_key,
                                       gekiso_context_shared(master, chart, deck, seeds,
                                                             *shared_curve_cache, music))
                             .first;
            }
            const GekisoContext &ctx_ref = ctx_it->second;

            if (pre_total && pre_slots) {
                result.power = *pre_total;
                result.slot_powers = *pre_slots;
            } else {
                std::vector<MemberState> ordered;
                std::vector<const SnapState *> selected;
                ordered.reserve(team.members.size());
                selected.reserve(team.members.size());
                for (size_t slot = 0; slot < team.members.size(); ++slot) {
                    ordered.push_back(members[static_cast<size_t>(team.members[slot])]);
                    selected.push_back(team.snaps[slot] < 0
                                           ? nullptr
                                           : &snaps[static_cast<size_t>(team.snaps[slot])]);
                }
                if (pre_power.valid) {
                    TeamPowerResult pr = pre_power.calc(ordered, selected, 0);
                    result.power = pr.total;
                    result.slot_powers = std::move(pr.slots);
                } else {
                    TeamPower power = team_power(prob, master, player, ordered, selected, 0, music);
                    result.power = power.total;
                    result.slot_powers = std::move(power.slots);
                }
            }
            result.detail.scores =
                score_orders_gekiso(master, chart, ctx_ref, result.power, skills);
            result.key = order_key(result.detail.scores, criterion);
            result.detail.skills = std::move(skills);
            result.detail.seeds = ctx_ref.seeds;
            return result;
        };
    };

    // Fast warm-start heuristic on large pools when bounded in non-oracle mode so strong Top-K
    // teams are found immediately before exact sharded DFS spends the remaining budget.
    WarmStartResult ws_res;
    double exact_time_limit_ms = time_limit_ms;
    if (!is_oracle && time_limit_ms > 0.0 && (n >= 8 || s >= 10)) {
        const double ws_budget = std::min(time_limit_ms * 0.40, 1500.0);
        auto ws_eval = make_evaluator();
        ws_res = run_gekisou_warm_start(master, player, members, snaps, music, chart, pre_power,
                                        slot_skill_table, snap_skill_class, constraints,
                                        allow_empty_snaps, eff_k, ws_budget, ws_eval,
                                        &gk_sup_proxy);
        const double spent_ms =
            std::chrono::duration<double, std::milli>(clock::now() - search_started).count();
        exact_time_limit_ms = std::max(1.0, time_limit_ms - spent_ms);
    }

    // Build sound member / prefix / leaf upper bounds and Pareto dominance predicate.
    // Falls back to +inf (no pruning) if any pool skill effect cannot be statically bounded.
    std::function<double(const std::vector<int> &, double)> member_ub_fn;
    std::function<double(const std::vector<int> &, const std::array<int, 5> &, size_t, double)>
        prefix_ub_fn;
    std::function<double(const std::vector<int> &, const std::array<int, 5> &, double)> leaf_ub_fn;
    std::function<bool(int, int, int)> skill_dom_fn;

    bool any_convert = false;
    for (size_t idx = 0; idx < n * width; ++idx)
        if (slot_skill_table[idx].convert.has_value())
            any_convert = true;
    bool any_damage = false;
    for (int8_t j : chart.judgements)
        if (master.live.damage[static_cast<size_t>(j)] != 0)
            any_damage = true;
    if (any_convert) {
        for (size_t j = 0; j < master.live.damage.size(); ++j)
            if (master.live.damage[j] != 0)
                any_damage = true;
    }
    bool any_neg_recovery = false;
    for (size_t idx = 0; idx < n * width; ++idx) {
        if (slot_skill_table[idx].recovery < 0)
            any_neg_recovery = true;
        for (const auto &[r, _] : slot_skill_table[idx].gated_recoveries)
            if (r < 0)
                any_neg_recovery = true;
    }
    const bool const_life_ok = (master.live.life_base > 0) && !any_damage && !any_neg_recovery;

    if (const_life_ok && !any_convert) {
        auto eq_gate = [](const LifeGate &ga, const LifeGate &gb) {
            if (ga.kind != gb.kind)
                return false;
            return ga.kind != 1 ||
                   (ga.op == gb.op && ga.value == gb.value && ga.positive == gb.positive);
        };
        skill_dom_fn = [&, eq_gate](int m_idx, int col_a, int col_b) -> bool {
            const size_t mi = static_cast<size_t>(m_idx);
            const size_t ca = static_cast<size_t>(col_a);
            const size_t cb = static_cast<size_t>(col_b);
            if (member_snap_gk_id[mi * width + ca] != member_snap_gk_id[mi * width + cb])
                return false;
            const SlotSkill &a = slot_skill_table[mi * width + ca];
            const SlotSkill &b = slot_skill_table[mi * width + cb];
            if (a.extension_ms < b.extension_ms || a.recovery != b.recovery ||
                a.gated_extensions.size() != b.gated_extensions.size() ||
                a.gated_recoveries.size() != b.gated_recoveries.size() ||
                a.effects.size() != b.effects.size())
                return false;
            for (size_t i = 0; i < a.gated_extensions.size(); ++i)
                if (a.gated_extensions[i].first != b.gated_extensions[i].first ||
                    !eq_gate(a.gated_extensions[i].second, b.gated_extensions[i].second))
                    return false;
            for (size_t i = 0; i < a.gated_recoveries.size(); ++i)
                if (a.gated_recoveries[i].first != b.gated_recoveries[i].first ||
                    !eq_gate(a.gated_recoveries[i].second, b.gated_recoveries[i].second))
                    return false;
            for (size_t i = 0; i < a.effects.size(); ++i) {
                const auto &ea = a.effects[i];
                const auto &eb = b.effects[i];
                if (ea.delta < 0 || eb.delta < 0 || ea.type != eb.type ||
                    !eq_gate(ea.gate, eb.gate) || ea.judgements != eb.judgements ||
                    ea.delta < eb.delta ||
                    window_ms(ea.seconds, a.extension_ms) < window_ms(eb.seconds, b.extension_ms))
                    return false;
            }
            return true;
        };
    }

    {
        bool bound_ok = (master.live.life_base > 0) && (master.live.life_onus <= 1.0f) &&
                        (chart.full.converted_count > 0) && (chart.full.events.size() <= 5);
        auto group_all_rows_have_pos_cond = [&](int32_t group, int32_t type) -> bool {
            auto git = master.condition_sets.find(group);
            if (git == master.condition_sets.end() || git->second.empty())
                return false;
            for (const auto &row : git->second) {
                bool row_has = false;
                for (int32_t cid : row)
                    if (auto cit = master.conditions.find(cid);
                        cit != master.conditions.end() && cit->second.type == type &&
                        cit->second.positive) {
                        row_has = true;
                        break;
                    }
                if (!row_has)
                    return false;
            }
            return true;
        };
        auto effect_upper = [&](const SkillEffectRow &eff, bool is_gk_sup, double &out_note,
                                double &out_combo, double &out_rush) -> bool {
            if (eff.value <= 0)
                return true;
            const int32_t t = eff.type;
            if (t != 2000 && t != 2001 && t != 2002 && t != 2003 && t != 2004)
                return true;
            double v = static_cast<double>(eff.value) / 10000.0;
            if (t == 2001 || t == 2003) {
                if (eff.max_value > 0) {
                    v = static_cast<double>(eff.max_value) / 10000.0;
                } else if (eff.cumulative_id > 0) {
                    auto cit = master.cumulative.find(eff.cumulative_id);
                    if (cit == master.cumulative.end())
                        return false;
                    const auto &cr = cit->second;
                    int64_t cap = cr.cap > 0 ? cr.cap : 0;
                    if (cap == 0) {
                        if (cr.type >= 3000 && cr.type <= 3005)
                            cap = 5;
                        else
                            return false;
                    }
                    v = static_cast<double>(eff.value) * static_cast<double>(cap) / 10000.0;
                }
                if (t == 2003)
                    out_combo += v;
                else
                    out_note += v;
                return true;
            }
            if (t == 2000 && is_gk_sup &&
                group_all_rows_have_pos_cond(eff.trigger_group, 7021)) {
                out_rush += v;
                return true;
            }
            if (eff.execute_limit > 0) {
                out_note += v * static_cast<double>(eff.execute_limit);
                return true;
            }
            return false;
        };
        std::vector<double> mem_gk_note(n, 0.0), mem_gk_combo(n, 0.0), mem_gk_rush(n, 0.0);
        std::vector<double> slot_gk_note(n * width, 0.0), slot_gk_combo(n * width, 0.0),
            slot_gk_rush(n * width, 0.0);
        for (size_t i = 0; i < n && bound_ok; ++i) {
            int32_t sid = members[i].card.gekiso_skill_id;
            if (sid) {
                auto it = master.gekiso_skills.find(sid);
                if (it != master.gekiso_skills.end()) {
                    const int32_t mt = it->second.mission_type;
                    if (mt == kMAll || active_missions.count(mt)) {
                        for (const auto &eff : it->second.effects) {
                            if (eff.level != members[i].growth.gekiso_skill_level)
                                continue;
                            if (static_group_impossible(eff.trigger_group, i) ||
                                static_group_impossible(eff.condition_group, i))
                                continue;
                            if (!effect_upper(eff, false, mem_gk_note[i], mem_gk_combo[i],
                                              mem_gk_rush[i])) {
                                bound_ok = false;
                                break;
                            }
                        }
                    }
                }
            }
            if (!bound_ok)
                break;
            for (size_t col = 0; col < width && bound_ok; ++col) {
                double gn = mem_gk_note[i];
                double gc = mem_gk_combo[i];
                double gr = mem_gk_rush[i];
                if (has_gk_skill[i] && col < s) {
                    for (size_t sl = 0; sl < 2 && bound_ok; ++sl) {
                        const int32_t ssid = snaps[col].card.gekiso_support_skill_ids[sl];
                        if (!ssid)
                            continue;
                        auto it = master.gekiso_support_skills.find(ssid);
                        if (it == master.gekiso_support_skills.end())
                            continue;
                        const int32_t mt = it->second.mission_type;
                        if (mt != kMAll && !active_missions.count(mt))
                            continue;
                        const int32_t lv = snaps[col].gekiso_skill_levels[sl];
                        for (const auto &eff : it->second.effects) {
                            if (eff.level != lv)
                                continue;
                            if (static_group_impossible(eff.trigger_group, i) ||
                                static_group_impossible(eff.condition_group, i))
                                continue;
                            if (!effect_upper(eff, true, gn, gc, gr)) {
                                bound_ok = false;
                                break;
                            }
                        }
                    }
                }
                slot_gk_note[i * width + col] = gn;
                slot_gk_combo[i * width + col] = gc;
                slot_gk_rush[i * width + col] = gr;
            }
        }
        if (bound_ok) {
            const double max_luck =
                chart.luck
                    ? static_cast<double>(std::min(100 + master.live.gekiso.rush_percent, 200)) /
                          100.0
                    : 1.0;

            bool has_miss = false;
            for (int8_t j : chart.judgements)
                if (j <= 2)
                    has_miss = true;
            float max_cf = 1.0f;
            if (auto it = master.live.combo.find(0); it != master.live.combo.end())
                for (const auto &[_, cum] : it->second)
                    max_cf = std::max(max_cf, f32(std::min(cum, 1.0f) + 1.0f));

            const size_t num_notes = chart.notes.size();
            const size_t num_fevers =
                std::min<size_t>(chart.full.fevers.size(), chart.setup.missions.size());
            // Include the 500ms kSEnd->kSComplete hold + 2 frames for kSFinish/kSkillPrev.
            auto is_luck_note = [&](size_t idx) -> bool {
                if (!chart.luck)
                    return false;
                const int32_t fr = get_frame(chart.notes[idx].time_ms);
                for (size_t r = 0; r < num_fevers; ++r) {
                    if (chart.setup.missions[r] != kMLuck)
                        continue;
                    const auto [fs, fe] = chart.full.fevers[r];
                    if (fr >= get_frame(fs) - 1 && fr <= get_frame(fe + 650) + 1)
                        return true;
                }
                return false;
            };
            std::vector<double> pref_w_all(num_notes + 1, 0.0);
            std::vector<double> pref_w_rush(num_notes + 1, 0.0);
            for (size_t i = 0; i < num_notes; ++i) {
                int8_t j = chart.judgements[i];
                float jf = chart.judge_frac[j];
                if (any_convert)
                    jf = std::max(jf, chart.judge_frac[5]);
                float cf = (any_convert && has_miss) ? max_cf : chart.combo_factor[i];
                double r_mult = 1.0;
                int8_t r = chart.range_of[i];
                if (r >= 0 && static_cast<size_t>(r) < chart.range_percent.size())
                    r_mult =
                        1.0 + std::max(0.0, static_cast<double>(chart.range_percent[r]) / 100.0);
                const bool luck_note = is_luck_note(i);
                const double w = static_cast<double>(chart.note_frac[i]) * static_cast<double>(jf) *
                                 static_cast<double>(cf) * (luck_note ? max_luck : 1.0) * r_mult;
                pref_w_all[i + 1] = pref_w_all[i] + w;
                pref_w_rush[i + 1] = pref_w_rush[i] + (luck_note ? w : 0.0);
            }
            const double base_weight_all = pref_w_all[num_notes];
            const double base_weight_rush = pref_w_rush[num_notes];

            std::vector<int32_t> ev_times;
            for (const auto &[_, tm] : chart.full.events)
                ev_times.push_back(tm);
            const size_t num_ev = ev_times.size();
            std::vector<size_t> ev_lo(num_ev, 0);
            for (size_t e = 0; e < num_ev; ++e) {
                ev_lo[e] = static_cast<size_t>(
                    std::lower_bound(chart.times.begin(), chart.times.end(), ev_times[e]) -
                    chart.times.begin());
            }

            std::vector<char> excluded_snap_ub(s, 0);
            for (int idx : constraints.excluded_snaps)
                if (idx >= 0 && idx < static_cast<int>(s))
                    excluded_snap_ub[static_cast<size_t>(idx)] = 1;
            auto col_allowed_ub = [&](size_t col) {
                if (col == s)
                    return allow_empty_snaps || constraints.no_snaps;
                return !constraints.no_snaps && !excluded_snap_ub[col];
            };

            std::vector<std::array<double, 5>> slot_ev_live(n * width, std::array<double, 5>{});
            std::vector<std::array<double, 5>> mem_max_ev_live(n, std::array<double, 5>{});
            std::vector<double> mem_max_gk_note(n, 0.0), mem_max_gk_combo(n, 0.0),
                mem_max_gk_rush(n, 0.0);
            for (size_t i = 0; i < n; ++i) {
                for (size_t col = 0; col < width; ++col) {
                    const auto &sk = slot_skill_table[i * width + col];
                    float ext = sk.extension_ms;
                    for (const auto &[ms, gate] : sk.gated_extensions) {
                        if (ms > 0.0f &&
                            (!const_life_ok || life_gate_matches(gate, master.live.life_base)))
                            ext = f32(ext + ms);
                    }
                    std::array<double, 5> ev_w{};
                    for (const auto &eff : sk.effects) {
                        if (eff.delta <= 0)
                            continue;
                        if (const_life_ok && !life_gate_matches(eff.gate, master.live.life_base))
                            continue;
                        const int32_t dur = window_ms(eff.seconds, ext);
                        if (dur <= 0)
                            continue;
                        const double add = static_cast<double>(eff.delta) / 100000.0;
                        for (size_t e = 0; e < num_ev; ++e) {
                            const size_t lo = ev_lo[e];
                            const int64_t end =
                                std::min<int64_t>(static_cast<int64_t>(ev_times[e]) + dur, kI32Max);
                            const size_t hi = static_cast<size_t>(
                                std::lower_bound(chart.times.begin() + static_cast<ptrdiff_t>(lo),
                                                 chart.times.end(), static_cast<int32_t>(end)) -
                                chart.times.begin());
                            ev_w[e] += add * (pref_w_all[hi] - pref_w_all[lo]);
                        }
                    }
                    slot_ev_live[i * width + col] = ev_w;
                    if (col_allowed_ub(col)) {
                        mem_max_gk_note[i] =
                            std::max(mem_max_gk_note[i], slot_gk_note[i * width + col]);
                        mem_max_gk_combo[i] =
                            std::max(mem_max_gk_combo[i], slot_gk_combo[i * width + col]);
                        mem_max_gk_rush[i] =
                            std::max(mem_max_gk_rush[i], slot_gk_rush[i * width + col]);
                        for (size_t e = 0; e < num_ev; ++e)
                            mem_max_ev_live[i][e] = std::max(mem_max_ev_live[i][e], ev_w[e]);
                    }
                }
            }

            // Exact 5-slot x E-event max-weight disjoint assignment DP (E <= 5).
            auto max_disjoint_live =
                [num_ev](const std::array<const std::array<double, 5> *, 5> &evs) -> double {
                if (num_ev == 0)
                    return 0.0;
                const int states = 1 << num_ev;
                std::array<double, 32> dp{};
                std::array<double, 32> next_dp{};
                dp.fill(-1.0);
                dp[0] = 0.0;
                for (size_t sl = 0; sl < 5; ++sl) {
                    next_dp = dp;
                    const auto &w = *evs[sl];
                    for (int mask = 0; mask < states; ++mask) {
                        const double cur = dp[static_cast<size_t>(mask)];
                        if (cur < 0.0)
                            continue;
                        for (size_t e = 0; e < num_ev; ++e) {
                            const int bit = 1 << e;
                            if (mask & bit)
                                continue;
                            const double val = cur + w[e];
                            if (val > next_dp[static_cast<size_t>(mask | bit)])
                                next_dp[static_cast<size_t>(mask | bit)] = val;
                        }
                    }
                    dp = next_dp;
                }
                double best = 0.0;
                for (int mask = 0; mask < states; ++mask)
                    if (dp[static_cast<size_t>(mask)] > best)
                        best = dp[static_cast<size_t>(mask)];
                return best;
            };

            const double scale = static_cast<double>(master.live.adjustment) *
                                 static_cast<double>(chart.difficulty_factor) /
                                 static_cast<double>(chart.full.converted_count);
            const double note_slack = static_cast<double>(num_notes + 3) * 2.0;

            auto eval_ub = [base_weight_all, base_weight_rush, scale, note_slack](
                               double max_power, double gk_note, double gk_combo, double gk_rush,
                               double live_w) {
                if (max_power < 0.0)
                    return std::numeric_limits<double>::infinity();
                return max_power * scale * (1.0 + gk_combo) *
                           (base_weight_all * (1.0 + gk_note) + base_weight_rush * gk_rush +
                            live_w) *
                           1.001 +
                       note_slack;
            };

            member_ub_fn = [eval_ub, max_disjoint_live, mem_max_gk_note, mem_max_gk_combo,
                            mem_max_gk_rush, mem_max_ev_live](const std::vector<int> &tm,
                                                              double max_power) -> double {
                double gn = 0.0, gc = 0.0, gr = 0.0;
                std::array<const std::array<double, 5> *, 5> evs{};
                for (size_t sl = 0; sl < 5; ++sl) {
                    const size_t mi = static_cast<size_t>(tm[sl]);
                    gn += mem_max_gk_note[mi];
                    gc += mem_max_gk_combo[mi];
                    gr += mem_max_gk_rush[mi];
                    evs[sl] = &mem_max_ev_live[mi];
                }
                return eval_ub(max_power, gn, gc, gr, max_disjoint_live(evs));
            };
            prefix_ub_fn = [eval_ub, max_disjoint_live, width, slot_gk_note, slot_gk_combo,
                            slot_gk_rush, slot_ev_live, mem_max_gk_note, mem_max_gk_combo,
                            mem_max_gk_rush, mem_max_ev_live](const std::vector<int> &tm,
                                                              const std::array<int, 5> &rep_cols,
                                                              size_t fixed_slots,
                                                              double max_power) -> double {
                double gn = 0.0, gc = 0.0, gr = 0.0;
                std::array<const std::array<double, 5> *, 5> evs{};
                for (size_t sl = 0; sl < 5; ++sl) {
                    const size_t mi = static_cast<size_t>(tm[sl]);
                    if (sl < fixed_slots) {
                        const size_t idx = mi * width + static_cast<size_t>(rep_cols[sl]);
                        gn += slot_gk_note[idx];
                        gc += slot_gk_combo[idx];
                        gr += slot_gk_rush[idx];
                        evs[sl] = &slot_ev_live[idx];
                    } else {
                        gn += mem_max_gk_note[mi];
                        gc += mem_max_gk_combo[mi];
                        gr += mem_max_gk_rush[mi];
                        evs[sl] = &mem_max_ev_live[mi];
                    }
                }
                return eval_ub(max_power, gn, gc, gr, max_disjoint_live(evs));
            };
            leaf_ub_fn = [eval_ub, max_disjoint_live, width,
                          slot_gk_note = std::move(slot_gk_note),
                          slot_gk_combo = std::move(slot_gk_combo),
                          slot_gk_rush = std::move(slot_gk_rush),
                          slot_ev_live = std::move(slot_ev_live)](
                             const std::vector<int> &tm, const std::array<int, 5> &rep_cols,
                             double max_power) -> double {
                double gn = 0.0, gc = 0.0, gr = 0.0;
                std::array<const std::array<double, 5> *, 5> evs{};
                for (size_t sl = 0; sl < 5; ++sl) {
                    const size_t idx =
                        static_cast<size_t>(tm[sl]) * width + static_cast<size_t>(rep_cols[sl]);
                    gn += slot_gk_note[idx];
                    gc += slot_gk_combo[idx];
                    gr += slot_gk_rush[idx];
                    evs[sl] = &slot_ev_live[idx];
                }
                return eval_ub(max_power, gn, gc, gr, max_disjoint_live(evs));
            };
        }
    }

    // Heuristic ordering bonus passed via input.skill().first (unused by B&B soundness bounds)
    // so walk_class_tuples visits mission-active skill classes before inactive higher-power snaps.
    std::vector<double> slot_rank_bonus(n * width, 0.0);
    {
        std::array<double, 7> judge_share{};
        if (!chart.judgements.empty()) {
            for (int8_t j : chart.judgements)
                if (j >= 0 && j < 7)
                    judge_share[static_cast<size_t>(j)] += 1.0;
            const double inv = 1.0 / static_cast<double>(chart.judgements.size());
            for (double &v : judge_share)
                v *= inv;
        }
        for (size_t idx = 0; idx < n * width; ++idx) {
            double sv = 0.0;
            const auto &sk = slot_skill_table[idx];
            for (const auto &eff : sk.effects) {
                if (eff.delta <= 0 || eff.seconds <= 0.0f)
                    continue;
                if (eff.gate.kind == 1 && !life_gate_matches(eff.gate, master.live.life_base))
                    continue;
                double weight = 1.0;
                if (eff.type == 2004) {
                    weight = 0.0;
                    for (int32_t j : eff.judgements)
                        if (j >= 0 && j < 7)
                            weight += judge_share[static_cast<size_t>(j)];
                }
                if (weight > 0.0)
                    sv += static_cast<double>(eff.delta) * weight *
                          (static_cast<double>(eff.seconds) +
                           static_cast<double>(sk.extension_ms) / 1000.0);
            }
            slot_rank_bonus[idx] = gk_sup_proxy[idx] * 3.0 + sv * 0.05;
        }
    }

    // Seed exact shards with the warm-start kth-best score so B&B prunes from node 0.
    std::optional<double> ws_floor;
    if (!is_oracle && k > 0 && ws_res.hits.size() >= static_cast<size_t>(k))
        ws_floor = ws_res.hits[static_cast<size_t>(k - 1)].key - 1e-6;

    auto run_shard = [&](std::optional<int> shard_idx,
                         std::optional<int> shard_cnt) -> SearchOutput {
        auto eval_team = make_evaluator();

        SearchInput input;
        input.master = &master;
        input.player = &player;
        input.members = &members;
        input.snaps = &snaps;
        input.music = music;
        input.pre_power = pre_power.valid ? &pre_power : nullptr;
        input.snap_skill_class = &snap_skill_class;
        input.prune_snap_classes = true;
        input.constraints = constraints;
        input.constraints.allow_empty_snaps = allow_empty_snaps;
        input.k = eff_k;
        input.time_limit_ms = exact_time_limit_ms;
        input.shard_index = shard_idx;
        input.shard_count = shard_cnt;
        input.floor = ws_floor;
        input.member_upper_bound = member_ub_fn;
        input.prefix_upper_bound = prefix_ub_fn;
        input.leaf_upper_bound = leaf_ub_fn;
        input.skill_dominates = skill_dom_fn;
        input.skill = [&slot_rank_bonus, width, s](int m, int sn) {
            const size_t col = sn < 0 ? s : static_cast<size_t>(sn);
            const double rk = slot_rank_bonus[static_cast<size_t>(m) * width + col];
            return std::make_pair(rk, std::numeric_limits<double>::max() / 16);
        };
        input.member_bonus = [](int) { return 0.0; };
        input.snap_bonus = [](int) { return 0.0; };
        input.bound = [](const Totals &) { return std::numeric_limits<double>::max() / 16; };
        input.interval = [](const Team &, const Totals &) {
            return std::make_pair(0.0, std::numeric_limits<double>::max() / 16);
        };
        input.exact = [&](const Team &team) { return eval_team(team, nullptr, nullptr); };
        input.exact_with_power = [&](const Team &team, double total_power,
                                     const std::vector<double> &slot_powers) {
            return eval_team(team, &total_power, &slot_powers);
        };
        return search_teams(input);
    };

    auto merge_hit = [&](std::vector<SearchHit> &target, SearchHit &&hit) {
        if (hit.set_key.empty())
            hit.set_key = team_set_key(hit.team, members);
        size_t existing = target.size();
        for (size_t i = 0; i < target.size(); ++i) {
            if (target[i].set_key == hit.set_key) {
                existing = i;
                break;
            }
        }
        if (existing < target.size() && target[existing].key >= hit.key)
            return;
        if (existing < target.size())
            target.erase(target.begin() + static_cast<ptrdiff_t>(existing));
        size_t at = target.size();
        while (at > 0 && target[at - 1].key < hit.key)
            --at;
        target.insert(target.begin() + static_cast<ptrdiff_t>(at), std::move(hit));
        if (static_cast<int>(target.size()) > eff_k)
            target.resize(static_cast<size_t>(eff_k));
    };

    unsigned int hw = std::thread::hardware_concurrency();
    int num_shards = std::min(static_cast<int>(hw > 0 ? hw : 4), 8);
    if (n < 5)
        num_shards = 1;
    std::vector<SearchOutput> shard_outputs;
    if (num_shards <= 1) {
        shard_outputs.push_back(run_shard(std::nullopt, std::nullopt));
    } else {
        shard_outputs.resize(static_cast<size_t>(num_shards));
        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(num_shards - 1));
        std::exception_ptr worker_exception;
        std::mutex exception_mtx;
        for (int idx = 1; idx < num_shards; ++idx) {
            workers.emplace_back([&, idx]() {
                try {
                    shard_outputs[static_cast<size_t>(idx)] = run_shard(idx, num_shards);
                } catch (...) {
                    std::lock_guard<std::mutex> lock(exception_mtx);
                    if (!worker_exception)
                        worker_exception = std::current_exception();
                }
            });
        }
        try {
            shard_outputs[0] = run_shard(0, num_shards);
        } catch (...) {
            std::lock_guard<std::mutex> lock(exception_mtx);
            if (!worker_exception)
                worker_exception = std::current_exception();
        }
        for (auto &w : workers)
            w.join();
        if (worker_exception)
            std::rethrow_exception(worker_exception);
    }

    SearchOutput merged;
    merged.proven = true;
    merged.stats.candidates = ws_res.candidates;
    merged.stats.exact = ws_res.exact;
    for (auto &hit : ws_res.hits)
        merge_hit(merged.hits, std::move(hit));

    for (auto &out : shard_outputs) {
        merged.proven = merged.proven && out.proven;
        if (out.has_bound) {
            merged.bound = merged.has_bound ? std::max(merged.bound, out.bound) : out.bound;
            merged.has_bound = true;
        }
        merged.stats.leaders += out.stats.leaders;
        merged.stats.member_nodes += out.stats.member_nodes;
        merged.stats.snap_nodes += out.stats.snap_nodes;
        merged.stats.candidates += out.stats.candidates;
        merged.stats.exact += out.stats.exact;
        for (auto &hit : out.hits)
            merge_hit(merged.hits, std::move(hit));
    }
    merged.stats.elapsed_ms =
        std::chrono::duration<double, std::milli>(clock::now() - search_started).count();
    return merged;
}

} // namespace gekisou_detail
} // namespace deckcalc
