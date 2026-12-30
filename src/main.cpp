#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "engine.hpp"
#include "event.hpp"
#include "gekisou.hpp"
#include "json.hpp"
#include "model.hpp"
#include "solver.hpp"

namespace {

using deckcalc::Engine;
using deckcalc::Evaluation;
using deckcalc::Formation;
using deckcalc::Json;
using deckcalc::JsonError;
using deckcalc::Problem;
using deckcalc::SpecError;

void usage() {
    std::cout
        << "deckcalc " << deckcalc::kToolVersion
        << "\n"
           "\n"
           "用法:\n"
           "  deckcalc validate -p problem.json [-o out.json]\n"
           "  deckcalc score    -p problem.json -f formation.json [-o out.json] [--detail]\n"
           "                    [--order-search exact|given]\n"
           "  deckcalc event    -p problem.json [-o out.json] [--time-limit S] [--method "
           "fast|exact]\n"
           "                    [--objective mean|score] (默认平均收益，score 为最佳顺序收益)\n"
           "                    [--challenge-problem challenge.json] [--leaders 61,62]\n"
           "                    [-p normal2.json ...] (批量计算并复用缓存)\n"
           "  deckcalc gekisou-score (-i input.json | -p problem.json -f formation.json) [-o "
           "out.json]\n"
           "                         [--assumed-placement 1..5] [--seeds 0,1] "
           "[--accuracy-just P] [--accuracy-great P] [--master-dir DIR]\n"
           "  deckcalc gekisou-score-batch -i input.json [-o out.json]\n"
           "  deckcalc gekisou-rank  (-i input.json | -p problem.json) [-k N] [--criterion "
           "mean|max|min]\n"
           "                         [--oracle] [--time-limit S | --time-limit-ms MS] "
           "[--assumed-placement 1..5] [--seeds 0,1]\n"
           "                         [--required-members IDS] [--excluded-members IDS] "
           "[--required-snaps IDS] [--excluded-snaps IDS]\n"
           "                         [--leader ID] [--candidates-file FILE] "
           "[--accuracy-just P] [--accuracy-great P] [--master-dir DIR] [-o out.json]\n"
           "  deckcalc rank     -p problem.json [-o out.json] [--top N] [--prove-top N] "
           "[--time-limit S]\n"
           "                    [--method auto|fast|exact] [--leaders 61,62] [--detail] [--quiet]\n"
           "                    [--objective mean|score|index] [--beam-width 64] [--restarts 4] "
           "[--anneal-steps 3000] [--seed 0]\n"
           "                    [--warm-start previous-results.json]\n"
           "                    [--exclude-member-sets excluded.json] "
           "(逐名证明时排除已证明成员组合)\n"
           "\n"
           "实验输入必须标记 input_mode=experimental，并显式传 --experimental。\n"
           "-p/-f 传 \"-\" 表示从 stdin 读取，-o 省略表示写到 stdout。\n";
}

struct Args {
    std::string command;
    std::string problem;
    std::vector<std::string> problems;
    std::string formation;
    std::string challenge_problem;
    std::string excluded_member_sets;
    std::string warm_start;
    std::string output;
    std::string order_search;
    std::string method = "auto";
    bool method_explicit = false;
    std::string objective = "theoretical_score";
    bool objective_explicit = false;
    bool experimental = false;
    std::string leaders;
    int top = 0;
    int prove_top = 0;
    int beam_width = 64, restarts = 4, anneal_steps = 3000;
    std::optional<int64_t> seed;
    double time_limit = -1;
    bool detail = false;
    bool quiet = false;
};

std::string need_value(int argc, char **argv, int &i, const char *flag) {
    if (i + 1 >= argc) {
        throw SpecError(std::string("参数缺少取值: ") + flag);
    }
    return argv[++i];
}

int64_t parse_int64_strict(const std::string &text, const char *flag) {
    size_t pos = 0;
    int64_t value = 0;
    try {
        value = std::stoll(text, &pos);
    } catch (const std::exception &) {
        throw SpecError(std::string("参数 ") + flag + " 需要有效整数，收到: " + text);
    }
    if (pos != text.size()) {
        throw SpecError(std::string("参数 ") + flag + " 包含非法字符: " + text);
    }
    return value;
}

int parse_int_strict(const std::string &text, const char *flag) {
    const int64_t value = parse_int64_strict(text, flag);
    if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) {
        throw SpecError(std::string("参数 ") + flag + " 超出整数范围: " + text);
    }
    return static_cast<int>(value);
}

double parse_double_strict(const std::string &text, const char *flag) {
    size_t pos = 0;
    double value = 0.0;
    try {
        value = std::stod(text, &pos);
    } catch (const std::exception &) {
        throw SpecError(std::string("参数 ") + flag + " 需要有效数字，收到: " + text);
    }
    if (pos != text.size() || !std::isfinite(value)) {
        throw SpecError(std::string("参数 ") + flag + " 需要有限数字，收到: " + text);
    }
    return value;
}

Args parse_args(int argc, char **argv) {
    Args args;
    if (argc < 2) {
        usage();
        std::exit(0);
    }
    args.command = argv[1];
    if (args.command == "-h" || args.command == "--help" || args.command == "help") {
        usage();
        std::exit(0);
    }
    if (args.command == "--version") {
        std::cout << deckcalc::kToolVersion << "\n";
        std::exit(0);
    }
    for (int i = 2; i < argc; ++i) {
        std::string flag = argv[i];
        if (flag == "-p" || flag == "--problem") {
            args.problems.push_back(need_value(argc, argv, i, "--problem"));
            args.problem = args.problems.front();
        } else if (flag == "--experimental") {
            args.experimental = true;
        } else if (flag == "--warm-start") {
            args.warm_start = need_value(argc, argv, i, "--warm-start");
        } else if (flag == "--exclude-member-sets") {
            args.excluded_member_sets = need_value(argc, argv, i, "--exclude-member-sets");
        } else if (flag == "--challenge-problem") {
            args.challenge_problem = need_value(argc, argv, i, "--challenge-problem");
        } else if (flag == "-f" || flag == "--formation") {
            args.formation = need_value(argc, argv, i, "--formation");
        } else if (flag == "-o" || flag == "--output") {
            args.output = need_value(argc, argv, i, "--output");
        } else if (flag == "--order-search") {
            args.order_search = need_value(argc, argv, i, "--order-search");
        } else if (flag == "--objective") {
            args.objective_explicit = true;
            args.objective = need_value(argc, argv, i, "--objective");
            if (args.objective == "mean")
                args.objective = "mean_score";
            if (args.objective == "score")
                args.objective = "theoretical_score";
        } else if (flag == "--method") {
            args.method_explicit = true;
            args.method = need_value(argc, argv, i, "--method");
        } else if (flag == "--prove-top") {
            args.prove_top =
                parse_int_strict(need_value(argc, argv, i, "--prove-top"), "--prove-top");
            if (args.prove_top <= 0)
                throw SpecError("--prove-top 必须为正数");
        } else if (flag == "--leaders") {
            args.leaders = need_value(argc, argv, i, "--leaders");
        } else if (flag == "--top") {
            args.top = parse_int_strict(need_value(argc, argv, i, "--top"), "--top");
        } else if (flag == "--time-limit") {
            args.time_limit =
                parse_double_strict(need_value(argc, argv, i, "--time-limit"), "--time-limit");
        } else if (flag == "--beam-width") {
            args.beam_width =
                parse_int_strict(need_value(argc, argv, i, "--beam-width"), "--beam-width");
        } else if (flag == "--restarts") {
            args.restarts = parse_int_strict(need_value(argc, argv, i, "--restarts"), "--restarts");
        } else if (flag == "--anneal-steps") {
            args.anneal_steps =
                parse_int_strict(need_value(argc, argv, i, "--anneal-steps"), "--anneal-steps");
        } else if (flag == "--seed") {
            args.seed = parse_int64_strict(need_value(argc, argv, i, "--seed"), "--seed");
        } else if (flag == "--detail") {
            args.detail = true;
        } else if (flag == "--quiet") {
            args.quiet = true;
        } else if (flag == "-h" || flag == "--help") {
            usage();
            std::exit(0);
        } else {
            throw SpecError("未知参数: " + flag);
        }
    }
    if (args.problem.empty()) {
        throw SpecError("缺少 --problem");
    }
    if (args.problems.size() > 1 && args.command != "event")
        throw SpecError("多个 --problem 仅用于 event 批量计算");
    if (std::count(args.problems.begin(), args.problems.end(), "-") +
            (args.challenge_problem == "-") >
        1)
        throw SpecError("stdin 只能读取一个输入");
    if (args.beam_width < 1 || args.restarts < 0 || args.anneal_steps < 0)
        throw SpecError("beam-width 必须 >=1，restarts/anneal-steps 必须 >=0");
    if (args.objective != "theoretical_score" && args.objective != "index" &&
        args.objective != "mean_score")
        throw SpecError("objective 必须为 mean/score/index");
    if (args.method != "auto" && args.method != "fast" && args.method != "exact")
        throw SpecError("method 必须为 auto/fast/exact");
    if (args.prove_top > 0) {
        if (args.method_explicit && args.method == "fast")
            throw SpecError("--prove-top 与 --method " + args.method + " 冲突，证明需要 exact");
        args.method = "exact";
        args.top = args.prove_top;
    }
    return args;
}

void write_output(const Json &document, const std::string &path) {
    if (path.empty() || path == "-") {
        std::cout << document.dump(2) << "\n";
        return;
    }
    FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        throw SpecError("无法写入 " + path);
    }
    std::string text = document.dump(2);
    text.push_back('\n');
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
}

Json problem_block(const Problem &problem, const Engine &engine) {
    Json catalog = Json::object();
    catalog.set("members", Json(static_cast<int64_t>(problem.catalog.members.size())));
    catalog.set("snapshots", Json(static_cast<int64_t>(problem.catalog.snapshots.size())));
    catalog.set("available_members", Json(static_cast<int64_t>(engine.members().size())));
    catalog.set("available_snapshots", Json(static_cast<int64_t>(engine.snapshots().size())));

    Json chart = Json::object();
    chart.set("difficulty", Json(problem.chart.difficulty));
    chart.set("level", Json(problem.chart.level));
    chart.set("judged_notes", Json(static_cast<int64_t>(engine.chart().judged_notes)));

    Json song = Json::object();
    song.set("id", Json(problem.song.id));
    song.set("title", Json(problem.song.title));
    song.set("type", Json(problem.song.type));

    Json block = Json::object();
    block.set("song", song);
    block.set("chart", chart);
    block.set("catalog", catalog);
    return block;
}

Json score_document(const Problem &problem, const Engine &engine, const Formation &formation,
                    const Args &args) {
    deckcalc::EvalOptions options;
    options.order_search =
        args.order_search.empty() ? problem.search.order_search : args.order_search;
    options.detail = args.detail;
    if (args.objective_explicit &&
        (args.objective == "theoretical_score" || args.objective == "mean_score") &&
        options.order_search == "given")
        throw SpecError("平均分或理论最高分需要枚举技能顺序，不能同时使用 --order-search given");
    Evaluation evaluation = args.objective_explicit && args.objective == "theoretical_score"
                                ? engine.evaluate_theoretical(formation, args.detail)
                            : args.objective == "mean_score" && options.order_search != "given"
                                ? engine.evaluate_mean(formation, args.detail)
                                : engine.evaluate(formation, options);

    Json results = Json::array();
    results.push_back(evaluation.to_json(args.detail, false, 0));

    Json document = Json::object();
    document.set("schema", Json(deckcalc::kSchemaResult));
    document.set("kind", Json("score"));
    document.set("input_mode", Json(problem.input_mode));
    Json tool = Json::object();
    tool.set("name", Json(deckcalc::kToolName));
    tool.set("version", Json(deckcalc::kToolVersion));
    document.set("tool", tool);
    document.set("problem", problem_block(problem, engine));
    document.set("model", engine.model_block());
    document.set("chart_analysis", engine.chart_analysis());
    document.set("results", results);
    Json warnings = Json::array();
    for (const std::string &warning : evaluation.warnings) {
        warnings.push_back(Json(warning));
    }
    document.set("warnings", warnings);
    return document;
}

Json rank_document(const Problem &problem, const Engine &engine, const deckcalc::RankResult &ranked,
                   const Args &args) {
    Json results = Json::array();
    int rank = 0;
    std::vector<std::string> warnings;
    for (const Evaluation &candidate : ranked.results) {
        Evaluation evaluation = candidate;
        if (args.detail) {
            Formation formation;
            formation.leader = candidate.leader;
            for (const auto &slot : candidate.slots)
                formation.slots.push_back(deckcalc::Slot{slot.member, slot.snapshot, slot.trigger});
            deckcalc::EvalOptions options;
            options.detail = true;
            evaluation = candidate.ranking_objective == "theoretical_score"
                             ? engine.evaluate_theoretical(formation, true)
                         : candidate.ranking_objective == "mean_score"
                             ? engine.evaluate_mean(formation, true)
                             : engine.evaluate(formation, options);
        }
        results.push_back(evaluation.to_json(args.detail, true, ++rank));
        for (const std::string &warning : evaluation.warnings) {
            bool seen = false;
            for (const std::string &existing : warnings) {
                seen = seen || existing == warning;
            }
            if (!seen) {
                warnings.push_back(warning);
            }
        }
    }

    Json document = Json::object();
    document.set("schema", Json(deckcalc::kSchemaResult));
    document.set("kind", Json("rank"));
    document.set("input_mode", Json(problem.input_mode));
    Json tool = Json::object();
    tool.set("name", Json(deckcalc::kToolName));
    tool.set("version", Json(deckcalc::kToolVersion));
    document.set("tool", tool);
    document.set("problem", problem_block(problem, engine));
    document.set("model", engine.model_block());
    document.set("chart_analysis", engine.chart_analysis());
    document.set("results", results);

    Json search = Json::object();
    search.set("method", Json(args.method));
    search.set("top", Json(static_cast<int64_t>(args.top > 0 ? args.top : problem.search.top)));
    if (args.prove_top > 0)
        search.set("prove_top", Json(static_cast<int64_t>(args.prove_top)));
    search.set("time_limit_s",
               Json(args.time_limit >= 0 ? args.time_limit : problem.search.time_limit_s));
    search.set("leaders", Json(args.leaders));
    document.set("search", search);
    document.set("audit", ranked.audit);

    Json warning_array = Json::array();
    for (const std::string &warning : warnings) {
        warning_array.push_back(Json(warning));
    }
    document.set("warnings", warning_array);
    return document;
}

std::vector<int64_t> parse_id_list(const std::string &text, const char *flag = "--leaders") {
    std::vector<int64_t> ids;
    std::string current;
    for (size_t i = 0; i <= text.size(); ++i) {
        char c = i < text.size() ? text[i] : ',';
        if (c == ',' || c == ' ') {
            if (!current.empty()) {
                ids.push_back(parse_int64_strict(current, flag));
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    return ids;
}

int run_gekisou_command(const std::string &command, int argc, char **argv) {
    std::string input_path;
    std::string problem_path;
    std::string formation_path;
    std::string output_path;
    std::string criterion;
    std::string master_dir;
    std::string candidates_file;
    std::optional<int64_t> top_k;
    std::optional<double> time_limit_ms;
    std::optional<int64_t> assumed_placement;
    std::optional<std::vector<int64_t>> seeds;
    std::optional<double> accuracy_just;
    std::optional<double> accuracy_great;
    std::optional<std::vector<int64_t>> required_members;
    std::optional<std::vector<int64_t>> excluded_members;
    std::optional<std::vector<int64_t>> required_snaps;
    std::optional<std::vector<int64_t>> excluded_snaps;
    std::optional<int64_t> leader_id;
    bool oracle = false;

    for (int i = 2; i < argc; ++i) {
        const std::string flag = argv[i];
        if (flag == "-h" || flag == "--help") {
            usage();
            std::exit(0);
        } else if (flag == "-i" || flag == "--input") {
            input_path = need_value(argc, argv, i, "--input");
        } else if (flag == "-p" || flag == "--problem") {
            problem_path = need_value(argc, argv, i, "--problem");
        } else if (flag == "-f" || flag == "--formation") {
            formation_path = need_value(argc, argv, i, "--formation");
        } else if (flag == "-o" || flag == "--output") {
            output_path = need_value(argc, argv, i, "--output");
        } else if (flag == "-k" || flag == "--top") {
            top_k = parse_int64_strict(need_value(argc, argv, i, "--top"), "--top");
        } else if (flag == "--criterion" || flag == "--objective") {
            criterion = need_value(argc, argv, i, "--criterion");
        } else if (flag == "--oracle") {
            oracle = true;
        } else if (flag == "--time-limit") {
            time_limit_ms =
                parse_double_strict(need_value(argc, argv, i, "--time-limit"), "--time-limit") *
                1000.0;
        } else if (flag == "--time-limit-ms") {
            time_limit_ms = parse_double_strict(need_value(argc, argv, i, "--time-limit-ms"),
                                                "--time-limit-ms");
        } else if (flag == "--assumed-placement") {
            assumed_placement = parse_int64_strict(need_value(argc, argv, i, "--assumed-placement"),
                                                   "--assumed-placement");
        } else if (flag == "--seeds") {
            seeds = parse_id_list(need_value(argc, argv, i, "--seeds"), "--seeds");
        } else if (flag == "--accuracy-just") {
            accuracy_just = parse_double_strict(need_value(argc, argv, i, "--accuracy-just"),
                                                "--accuracy-just");
        } else if (flag == "--accuracy-great") {
            accuracy_great = parse_double_strict(need_value(argc, argv, i, "--accuracy-great"),
                                                 "--accuracy-great");
        } else if (flag == "--master-dir") {
            master_dir = need_value(argc, argv, i, "--master-dir");
        } else if (flag == "--candidates-file") {
            candidates_file = need_value(argc, argv, i, "--candidates-file");
        } else if (flag == "--required-members") {
            required_members = parse_id_list(need_value(argc, argv, i, "--required-members"),
                                             "--required-members");
        } else if (flag == "--excluded-members") {
            excluded_members = parse_id_list(need_value(argc, argv, i, "--excluded-members"),
                                             "--excluded-members");
        } else if (flag == "--required-snaps" || flag == "--required-snapshots") {
            required_snaps =
                parse_id_list(need_value(argc, argv, i, "--required-snaps"), "--required-snaps");
        } else if (flag == "--excluded-snaps" || flag == "--excluded-snapshots") {
            excluded_snaps =
                parse_id_list(need_value(argc, argv, i, "--excluded-snaps"), "--excluded-snaps");
        } else if (flag == "--leader") {
            leader_id = parse_int64_strict(need_value(argc, argv, i, "--leader"), "--leader");
        } else {
            throw SpecError("未知参数: " + flag);
        }
    }
    if (input_path.empty() && problem_path.empty()) {
        throw SpecError("缺少 --input 或 --problem");
    }
    Json input = input_path.empty() ? Json::object() : Json::read(input_path);
    if (!problem_path.empty()) {
        input.set("problem", problem_path == "-" ? Json::read("-") : Json(problem_path));
    }
    if (!formation_path.empty()) {
        input.set("formation", Json::read(formation_path));
    }
    if (!master_dir.empty()) {
        input.set("master_dir", Json(master_dir));
    }
    if (!candidates_file.empty()) {
        input.set("candidates", Json::read(candidates_file));
    }
    if (top_k) {
        input.set("k", Json(*top_k));
    }
    if (!criterion.empty()) {
        input.set("criterion", Json(criterion));
    }
    if (oracle) {
        input.set("oracle", Json(true));
    }
    auto to_json_ids = [](const std::vector<int64_t> &ids) {
        Json arr = Json::array();
        for (int64_t id : ids)
            arr.push_back(Json(id));
        return arr;
    };
    if (required_members || excluded_members || required_snaps || excluded_snaps || leader_id) {
        Json cons = input.find("constraints") && input.find("constraints")->is_object()
                        ? *input.find("constraints")
                        : Json::object();
        if (required_members)
            cons.set("required_members", to_json_ids(*required_members));
        if (excluded_members)
            cons.set("excluded_members", to_json_ids(*excluded_members));
        if (required_snaps)
            cons.set("required_snaps", to_json_ids(*required_snaps));
        if (excluded_snaps)
            cons.set("excluded_snaps", to_json_ids(*excluded_snaps));
        if (leader_id)
            cons.set("leader", Json(*leader_id));
        input.set("constraints", std::move(cons));
    }
    if (time_limit_ms || assumed_placement || seeds || accuracy_just || accuracy_great) {
        Json opts = input.find("options") && input.find("options")->is_object()
                        ? *input.find("options")
                        : Json::object();
        if (time_limit_ms)
            opts.set("time_limit_ms", Json(*time_limit_ms));
        if (assumed_placement)
            opts.set("assumed_placement", Json(*assumed_placement));
        if (seeds)
            opts.set("seeds", to_json_ids(*seeds));
        if (accuracy_just || accuracy_great) {
            Json acc = opts.find("accuracy") && opts.find("accuracy")->is_object()
                           ? *opts.find("accuracy")
                           : Json::object();
            if (accuracy_just)
                acc.set("just", Json(*accuracy_just));
            if (accuracy_great)
                acc.set("great", Json(*accuracy_great));
            opts.set("accuracy", std::move(acc));
        }
        input.set("options", std::move(opts));
    }
    const Json output = command == "gekisou-score"
                            ? deckcalc::handle_gekisou_score(input)
                            : (command == "gekisou-score-batch"
                                   ? deckcalc::handle_gekisou_score_batch(input)
                                   : deckcalc::handle_gekisou_rank(input));
    write_output(output, output_path);
    return 0;
}

}

int main(int argc, char **argv) {
    const std::string first = argc > 1 ? argv[1] : "";
    if (first == "gekisou-score" || first == "gekisou-score-batch" || first == "gekisou-rank") {
        try {
            return run_gekisou_command(first, argc, argv);
        } catch (const std::exception &error) {
            Json failure = Json::object();
            failure.set("status", Json("error"));
            failure.set("message", Json(error.what()));
            std::cerr << failure.dump(0) << "\n";
            return 1;
        }
    }
    try {
        Args args = parse_args(argc, argv);
        if (args.command != "validate" && args.command != "score" && args.command != "rank" &&
            args.command != "event") {
            throw SpecError("未知子命令: " + args.command);
        }

        Problem problem = deckcalc::parse_problem(Json::read(args.problem));
        auto check_mode = [&](const Problem &input) {
            if (input.input_mode == "experimental" && !args.experimental)
                throw SpecError("实验输入需要显式传 --experimental");
        };
        check_mode(problem);
        if (!args.objective_explicit && (problem.input_mode == "game" || args.command == "event"))
            args.objective = "mean_score";
        if (args.objective == "index" && problem.input_mode == "game")
            throw SpecError("index 是实验代理目标；游戏推荐请使用 mean 或 score");
        if (args.seed)
            problem.search.seed = *args.seed;

        if (args.command == "validate") {
            Json describe = problem.describe();
            describe.set("ok", Json(true));
            Json tool = Json::object();
            tool.set("name", Json(deckcalc::kToolName));
            tool.set("version", Json(deckcalc::kToolVersion));
            describe.set("tool", tool);
            write_output(describe, args.output);
            return 0;
        }

        deckcalc::EngineCache engine_cache;
        Engine engine(problem, args.command == "event" ? &engine_cache : nullptr);
        if (args.command == "score") {
            if (args.formation.empty()) {
                throw SpecError("score 需要 --formation");
            }
            Formation formation = deckcalc::parse_formation(Json::read(args.formation));
            write_output(score_document(problem, engine, formation, args), args.output);
            return 0;
        }

        deckcalc::RankOptions options;
        options.method = args.method;
        options.objective = args.objective;
        options.top = args.top > 0 ? args.top : problem.search.top;
        options.time_limit_s = args.time_limit >= 0 ? args.time_limit : problem.search.time_limit_s;
        options.beam_width = args.beam_width;
        options.restarts = args.restarts;
        options.anneal_steps = args.anneal_steps;
        options.verbose = !args.quiet;
        options.leaders = parse_id_list(args.leaders);
        if (!args.warm_start.empty()) {
            if (args.command != "rank")
                throw SpecError("warm-start 仅用于 rank");
            const Json seeds = Json::read(args.warm_start);
            const Json *rows = seeds.is_array() ? &seeds : seeds.find("results");
            if (!rows || !rows->is_array())
                throw SpecError("warm-start 需要 formation 数组或带 results 的计算结果");
            for (const auto &row : rows->items()) {
                if (row.find("slots"))
                    options.initial_formations.push_back(deckcalc::parse_formation(row));
                else {
                    Formation formation;
                    formation.leader = row.at("leader").as_int64();
                    for (const auto &a : row.at("assignments").items()) {
                        const auto trigger = a.at("trigger").as_int64();
                        if (trigger < 1 || trigger > engine.team_size())
                            throw SpecError("warm-start 技能触发位越界");
                        formation.slots.push_back(deckcalc::Slot{a.at("member").as_int64(),
                                                                 a.at("snapshot").as_int64(),
                                                                 static_cast<int>(trigger)});
                    }
                    options.initial_formations.push_back(std::move(formation));
                }
            }
        }
        if (!args.excluded_member_sets.empty()) {
            if (args.command != "rank")
                throw SpecError("exclude-member-sets 仅用于 rank");
            Json excluded = Json::read(args.excluded_member_sets);
            for (const auto &row : excluded.items()) {
                std::vector<int64_t> ids;
                for (const auto &value : row.items())
                    ids.push_back(value.as_int64());
                options.excluded_member_sets.push_back(std::move(ids));
            }
        }
        if (!args.quiet) {
            options.progress = [](const std::string &message) { std::cerr << message << "\n"; };
        }
        if (args.command == "event") {
            std::optional<Problem> challenge;
            std::unique_ptr<Engine> challenge_engine;
            if (!args.challenge_problem.empty()) {
                challenge.emplace(deckcalc::parse_problem(Json::read(args.challenge_problem)));
                check_mode(*challenge);
                if (challenge->input_mode != problem.input_mode)
                    throw SpecError("普通曲与课题曲的输入模式必须一致");
                challenge_engine = std::make_unique<Engine>(*challenge, &engine_cache);
            }
            deckcalc::EventSearchCache phase_cache;
            auto calculate = [&](const Problem &input, const Engine &model) {
                auto per_song = options;
                per_song.time_limit_s =
                    args.time_limit >= 0 ? args.time_limit : input.search.time_limit_s;
                return deckcalc::event_recommend(model, per_song, challenge_engine.get(),
                                                 &phase_cache);
            };
            Json first_plan = calculate(problem, engine);
            if (args.problems.size() == 1) {
                write_output(first_plan, args.output);
                return 0;
            }
            Json plans = Json::array();
            plans.push_back(std::move(first_plan));
            for (size_t i = 1; i < args.problems.size(); ++i) {
                Problem next = deckcalc::parse_problem(Json::read(args.problems[i]));
                check_mode(next);
                if (next.input_mode != problem.input_mode)
                    throw SpecError("批量输入的模式必须一致");
                if (args.seed)
                    next.search.seed = *args.seed;
                Engine model(next, &engine_cache);
                plans.push_back(calculate(next, model));
            }
            Json out = Json::object();
            out.set("schema", Json("ournotes-event-batch@1"));

            auto compare_batch_finite = [](const Json &a, const Json &b,
                                           const std::string &primary) -> bool {
                const std::string secondary = (primary == "pt") ? "shop_currency_expected" : "pt";
                double pa = deckcalc::num_field(a, primary.c_str());
                double pb = deckcalc::num_field(b, primary.c_str());
                if (pa != pb)
                    return pa > pb;
                double sa = deckcalc::num_field(a, secondary.c_str());
                double sb = deckcalc::num_field(b, secondary.c_str());
                if (sa != sb)
                    return sa > sb;
                double ca = deckcalc::num_field(a, "remaining_cp");
                double cb = deckcalc::num_field(b, "remaining_cp");
                if (ca != cb)
                    return ca > cb;
                int64_t sa_id = deckcalc::int_field(a, "song_id");
                int64_t sb_id = deckcalc::int_field(b, "song_id");
                if (sa_id != sb_id)
                    return sa_id < sb_id;
                int64_t na = deckcalc::int_field(a, "normal_candidate");
                int64_t nb = deckcalc::int_field(b, "normal_candidate");
                if (na != nb)
                    return na < nb;
                return deckcalc::int_field(a, "challenge_candidate") <
                       deckcalc::int_field(b, "challenge_candidate");
            };

            auto compare_batch_cycles = [](const Json &a, const Json &b,
                                           const std::string &primary) -> bool {
                const std::string secondary = (primary == "pt") ? "shop_currency_expected" : "pt";
                double pa = deckcalc::num_field(a.at("amortized_per_normal_live"), primary.c_str());
                double pb = deckcalc::num_field(b.at("amortized_per_normal_live"), primary.c_str());
                if (pa != pb)
                    return pa > pb;
                double sa =
                    deckcalc::num_field(a.at("amortized_per_normal_live"), secondary.c_str());
                double sb =
                    deckcalc::num_field(b.at("amortized_per_normal_live"), secondary.c_str());
                if (sa != sb)
                    return sa > sb;
                double ra = deckcalc::num_field(a, "challenge_runs_per_normal_live");
                double rb = deckcalc::num_field(b, "challenge_runs_per_normal_live");
                if (ra != rb)
                    return ra > rb;
                int64_t sa_id = deckcalc::int_field(a, "song_id");
                int64_t sb_id = deckcalc::int_field(b, "song_id");
                if (sa_id != sb_id)
                    return sa_id < sb_id;
                int64_t na = deckcalc::int_field(a, "normal_candidate");
                int64_t nb = deckcalc::int_field(b, "normal_candidate");
                if (na != nb)
                    return na < nb;
                return deckcalc::int_field(a, "challenge_candidate") <
                       deckcalc::int_field(b, "challenge_candidate");
            };

            Json batch_finite_rec = Json::object();
            Json batch_cycle_rec = Json::object();
            std::optional<Json> best_pt_finite;
            std::optional<Json> best_shop_finite;
            std::optional<Json> best_pt_cycle;
            std::optional<Json> best_shop_cycle;
            size_t best_pt_finite_idx = 0, best_shop_finite_idx = 0;
            size_t best_pt_cycle_idx = 0, best_shop_cycle_idx = 0;
            bool any_finite = false;

            for (size_t p_idx = 0; p_idx < plans.items().size(); ++p_idx) {
                const auto &p = plans.items()[p_idx];
                int64_t song_id = deckcalc::int_field(p, "normal_song_id");
                if (const Json *rec = p.find("recommended_finite_budget")) {
                    any_finite = true;
                    if (const Json *pt_plan = rec->find("pt")) {
                        if (!pt_plan->is_null()) {
                            Json cand = *pt_plan;
                            cand.set("song_id", Json(song_id));
                            if (!best_pt_finite ||
                                compare_batch_finite(cand, *best_pt_finite, "pt")) {
                                best_pt_finite = cand;
                                best_pt_finite_idx = p_idx;
                            }
                        }
                    }
                    if (const Json *shop_plan = rec->find("shop_currency_expected")) {
                        if (!shop_plan->is_null()) {
                            Json cand = *shop_plan;
                            cand.set("song_id", Json(song_id));
                            if (!best_shop_finite ||
                                compare_batch_finite(cand, *best_shop_finite,
                                                     "shop_currency_expected")) {
                                best_shop_finite = cand;
                                best_shop_finite_idx = p_idx;
                            }
                        }
                    }
                }
                if (const Json *rec = p.find("recommended")) {
                    if (const Json *pt_cycle = rec->find("pt")) {
                        if (!pt_cycle->is_null()) {
                            Json cand = *pt_cycle;
                            cand.set("song_id", Json(song_id));
                            if (!best_pt_cycle ||
                                compare_batch_cycles(cand, *best_pt_cycle, "pt")) {
                                best_pt_cycle = cand;
                                best_pt_cycle_idx = p_idx;
                            }
                        }
                    }
                    if (const Json *shop_cycle = rec->find("shop_currency_expected")) {
                        if (!shop_cycle->is_null()) {
                            Json cand = *shop_cycle;
                            cand.set("song_id", Json(song_id));
                            if (!best_shop_cycle ||
                                compare_batch_cycles(cand, *best_shop_cycle,
                                                     "shop_currency_expected")) {
                                best_shop_cycle = cand;
                                best_shop_cycle_idx = p_idx;
                            }
                        }
                    }
                }
            }

            if (best_pt_cycle) {
                Json pt_item = *best_pt_cycle;
                pt_item.set("plan_index", Json(static_cast<int64_t>(best_pt_cycle_idx)));
                batch_cycle_rec.set("pt", std::move(pt_item));
            }
            if (best_shop_cycle) {
                Json shop_item = *best_shop_cycle;
                shop_item.set("plan_index", Json(static_cast<int64_t>(best_shop_cycle_idx)));
                batch_cycle_rec.set("shop_currency_expected", std::move(shop_item));
            }
            out.set("recommended", std::move(batch_cycle_rec));

            if (any_finite && best_pt_finite && best_shop_finite) {
                Json pt_item = *best_pt_finite;
                pt_item.set("plan_index", Json(static_cast<int64_t>(best_pt_finite_idx)));
                batch_finite_rec.set("pt", std::move(pt_item));

                Json shop_item = *best_shop_finite;
                shop_item.set("plan_index", Json(static_cast<int64_t>(best_shop_finite_idx)));
                batch_finite_rec.set("shop_currency_expected", std::move(shop_item));

                Json tradeoff = Json::object();
                double pt_at_best_pt = deckcalc::num_field(*best_pt_finite, "pt");
                double shop_at_best_pt =
                    deckcalc::num_field(*best_pt_finite, "shop_currency_expected");
                double pt_at_best_shop = deckcalc::num_field(*best_shop_finite, "pt");
                double shop_at_best_shop =
                    deckcalc::num_field(*best_shop_finite, "shop_currency_expected");
                tradeoff.set("event_points_lost_with_shop_plan",
                             Json(pt_at_best_pt - pt_at_best_shop));
                tradeoff.set("event_items_lost_with_pt_plan",
                             Json(shop_at_best_shop - shop_at_best_pt));
                batch_finite_rec.set("tradeoff_summary", tradeoff);
                out.set("recommended_finite_budget", std::move(batch_finite_rec));
                out.set("finite_budget_tradeoff", std::move(tradeoff));
            }

            out.set("plans", std::move(plans));
            out.set("engine_cache", engine_cache.audit());
            out.set("search_cache", phase_cache.audit());
            write_output(out, args.output);
            return 0;
        }
        deckcalc::RankResult ranked = deckcalc::rank_formations(engine, options);
        write_output(rank_document(problem, engine, ranked, args), args.output);
        return 0;
    } catch (const SpecError &error) {
        std::cerr << "错误: " << error.what() << "\n";
        return 2;
    } catch (const JsonError &error) {
        std::cerr << "错误: " << error.what() << "\n";
        return 2;
    } catch (const std::exception &error) {
        std::cerr << "错误: " << error.what() << "\n";
        return 3;
    }
}
