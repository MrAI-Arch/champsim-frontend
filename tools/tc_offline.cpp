// tc_offline.cpp
// 离线候选 trace 统计：不跑时序模型，只用"稳定表"在 ChampSim trace 上按提交顺序回放，
// 统计候选 trace 的长度、结束原因、收益，以及装下热 trace 需要多少项 trace cache。
//
// 编译：g++ -O2 -std=c++17 -o tc_offline tc_offline.cpp
// 用法：./tc_offline --trace foo.champsimtrace.xz --out outdir [选项]
//   见 --help。
//
// 读取标准 ChampSim trace 格式（每条指令 64 字节的 input_instr），
// 分支类型按 ChampSim 的规则由寄存器读写推断。

#include "trace_common.h"

// ---------------- 参数 ----------------
struct Config {
  std::string trace, out = "tc_out";
  std::string register_map;
  unsigned W = 16;              // 取指宽度，也是一条 trace 的指令数上限
  unsigned max_taken = 5;       // 一条 trace 最多包含的 taken 分支数
  unsigned fetch_bytes = 64;    // 普通取指块的字节窗口
  bool aligned = true;          // 字节窗口是否按 fetch_bytes 对齐
  unsigned bias_entries = 4096; // 稳定表项数；0 表示每个 PC 一项、无别名
  unsigned ctr_bits = 4;        // 稳定表计数器位数
  unsigned T = 15;              // 稳定阈值
  unsigned delta = 0;           // 收益门槛：收益 >= delta 的候选才作为 trace 交付
  unsigned P = 2;               // 训练门槛：同一条 trace 出现 >= P 次才计入容量统计
  uint64_t max_trace_stats = 5000000;  // Fail explicitly rather than silently dropping cold traces.
  uint64_t warmup = 0;          // 预热指令数（只更新稳定表，不计统计）
  uint64_t max_instr = 0;       // 统计的指令数上限；0 表示读到 trace 结束
};

static void usage() {
  std::printf(
      "用法: tc_offline --trace FILE [选项]\n"
      "  --trace FILE        ChampSim trace（.xz / .gz / 未压缩）\n"
      "  --register-map FILE 每个 trace 的 registers.tsv（默认特殊寄存器 6/25/26）\n"
      "  --out DIR           输出目录（默认 tc_out）\n"
      "  --width N           取指宽度 W，也是 trace 指令数上限（默认 16）\n"
      "  --max-taken N       一条 trace 最多包含的 taken 分支数（默认 5）\n"
      "  --fetch-bytes N     普通取指块字节窗口（默认 64）\n"
      "  --unaligned         字节窗口从起点 PC 开始，不按 N 字节对齐（默认对齐）\n"
      "  --bias-entries N    稳定表项数，0 = 每 PC 一项（默认 4096）\n"
      "  --ctr-bits N        稳定表计数器位数（默认 4）\n"
      "  --T N               稳定阈值（默认 15）\n"
      "  --delta N           收益门槛 Δ（默认 0）\n"
      "  --P N               训练门槛：出现 >= P 次才算热 trace（默认 2）\n"
      "  --max-trace-stats N  最大不同 trace 统计数（默认 5000000；超过则报错）\n"
      "  --warmup N          预热指令数（默认 0）\n"
      "  --max-instr N       统计指令数上限（默认 0 = 到结尾）\n");
}

// ---------------- 候选 trace ----------------
enum EndReason : uint8_t { R_UNSTABLE = 0, R_INDIRECT, R_RETURN, R_OTHER, R_TAKEN_CAP, R_WIDTH, R_EOF, NUM_REASON };
static const char* reason_name[NUM_REASON] = {"unstable_cond", "indirect", "return", "other_branch",
                                              "taken_cap", "width", "eof"};

struct Cand {
  unsigned len = 0, ntaken = 0, crossings = 0;
  EndReason reason = R_EOF;
  uint64_t sig = 0;
};

struct TraceStat {
  uint64_t count = 0, start = 0, last = 0;
  uint32_t len = 0, gain = 0;
  std::vector<uint64_t> taken_pcs;
};

static int run(int argc, char** argv) {
  Config cfg;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto val = [&]() -> std::string {
      if (i + 1 >= argc) { usage(); std::exit(1); }
      return argv[++i];
    };
    if (a == "--trace") cfg.trace = val();
    else if (a == "--register-map") cfg.register_map = val();
    else if (a == "--out") cfg.out = val();
    else if (a == "--width") cfg.W = std::stoul(val());
    else if (a == "--max-taken") cfg.max_taken = std::stoul(val());
    else if (a == "--fetch-bytes") cfg.fetch_bytes = std::stoul(val());
    else if (a == "--unaligned") cfg.aligned = false;
    else if (a == "--bias-entries") cfg.bias_entries = std::stoul(val());
    else if (a == "--ctr-bits") cfg.ctr_bits = std::stoul(val());
    else if (a == "--T") cfg.T = std::stoul(val());
    else if (a == "--delta") cfg.delta = std::stoul(val());
    else if (a == "--P") cfg.P = std::stoul(val());
    else if (a == "--max-trace-stats") cfg.max_trace_stats = std::stoull(val());
    else if (a == "--warmup") cfg.warmup = std::stoull(val());
    else if (a == "--max-instr") cfg.max_instr = std::stoull(val());
    else if (a == "--help" || a == "-h") { usage(); return 0; }
    else { std::fprintf(stderr, "未知参数 %s\n", a.c_str()); usage(); return 1; }
  }
  if (cfg.trace.empty()) { usage(); return 1; }
  if (cfg.W == 0 || cfg.W > 1024 || cfg.max_taken == 0 || cfg.max_taken > 1024 ||
      cfg.fetch_bytes == 0 || cfg.ctr_bits == 0 || cfg.ctr_bits > 8 ||
      cfg.T > ((1u << cfg.ctr_bits) - 1) || cfg.P == 0)
    throw std::runtime_error("Invalid width / taken limit / fetch bytes / stability counter / P");
  if ((cfg.fetch_bytes & (cfg.fetch_bytes - 1)) != 0 && cfg.aligned) {
    std::fprintf(stderr, "--fetch-bytes 需为 2 的幂（对齐模式）\n"); return 1;
  }
  std::filesystem::create_directories(cfg.out);
  load_register_map(cfg.register_map);

  const unsigned W = cfg.W;
  Reader rd(cfg.trace);
  BiasTable bias(cfg.bias_entries, cfg.ctr_bits, cfg.T);
  BaselineSeg base(W, cfg.fetch_bytes, cfg.aligned);

  // Warm up exactly before opening any measured delivery unit.
  Instr warm;
  for (uint64_t i = 0; i < cfg.warmup; i++) {
    if (!rd.next(warm)) throw std::runtime_error("Trace is shorter than requested warmup");
    if (warm.kind == COND) bias.update(warm.ip, warm.taken);
  }

  std::deque<Instr> buf;
  uint64_t read_measured = 0;
  auto fill = [&](size_t n) {
    Instr in;
    while (buf.size() < n && (!cfg.max_instr || read_measured < cfg.max_instr) && rd.next(in)) {
      buf.push_back(in);
      read_measured++;
    }
  };

  // ---- 统计量 ----
  uint64_t n_instr = 0;                  // 统计区间指令数
  std::array<uint64_t, NUM_KIND> n_kind{};
  uint64_t n_taken = 0, n_cond = 0, n_cond_stable = 0;
  uint64_t units = 0, units_tc = 0, instr_tc = 0;
  uint64_t cand_all = 0, cand_elig = 0, cand_admit = 0, cand_zero_taken_longer = 0;
  std::vector<uint64_t> len_all(W + 1, 0), len_elig(W + 1, 0), gain_elig(W + 1, 0), fb_hist(W + 1, 0);
  std::vector<uint64_t> cross_hist(cfg.max_taken + 1, 0);
  std::vector<uint64_t> line_hist(W + 1, 0), delivered_hist(W + 1, 0);
  std::array<uint64_t, NUM_REASON> reason_all{}, reason_elig{}, reason_len_sum{}, reason_gain_sum{};
  uint64_t gain_sum_elig = 0, len_sum_elig = 0;
  std::unordered_map<uint64_t, TraceStat> traces;
  std::vector<uint64_t> taken_pcs;
  taken_pcs.reserve(cfg.max_taken);

  const bool stats_on = true;

  while (true) {
    if (cfg.max_instr && n_instr >= cfg.max_instr) break;
    fill(W + 2);
    if (buf.empty()) break;

    // 1) 从当前起点按普通取指规则切出第一块
    const uint64_t s_ip = buf[0].ip;
    const uint64_t wend = cfg.aligned ? (s_ip & ~(uint64_t)(cfg.fetch_bytes - 1)) + cfg.fetch_bytes
                                      : s_ip + cfg.fetch_bytes;
    unsigned fb = 0;
    {
      bool prev_taken = false;
      for (size_t i = 0; i < buf.size(); i++) {
        const Instr& in = buf[i];
        if (i > 0 && (prev_taken || in.ip >= wend || in.ip < s_ip)) break;
        fb++;
        if (fb == W) break;
        prev_taken = is_taken_branch(in);
      }
    }

    // 2) 从同一起点拼候选 trace
    Cand c;
    c.sig = mix(0, s_ip);
    bool last_counted_taken = false;
    for (size_t i = 0;; i++) {
      if (i >= buf.size()) { c.reason = R_EOF; break; }
      const Instr& in = buf[i];
      c.len++;
      last_counted_taken = false;
      bool stop = false;
      if (in.kind != NONE) {
        switch (in.kind) {
          case COND:
            if (!bias.stable(in.ip, in.taken)) { c.reason = R_UNSTABLE; stop = true; }
            else if (in.taken) { c.ntaken++; last_counted_taken = true; }
            break;
          case DJMP:
          case DCALL:
            c.ntaken++; last_counted_taken = true; break;
          case IND:
          case ICALL: c.reason = R_INDIRECT; stop = true; break;
          case RET: c.reason = R_RETURN; stop = true; break;
          default: c.reason = R_OTHER; stop = true; break;
        }
        if (last_counted_taken) c.sig = mix(c.sig, in.ip);
        if (!stop && last_counted_taken && c.ntaken == cfg.max_taken) { c.reason = R_TAKEN_CAP; stop = true; }
      }
      if (stop) break;
      if (c.len == W) { c.reason = R_WIDTH; break; }
    }
    c.crossings = c.ntaken - (last_counted_taken ? 1 : 0);
    c.sig = mix(mix(c.sig, c.len), buf[c.len - 1].ip);

    const bool eligible = c.crossings >= 1;
    const unsigned gain = c.len > fb ? c.len - fb : 0;
    const bool admit = eligible && gain >= cfg.delta;
    const unsigned unit_len = admit ? c.len : fb;

    if (stats_on) {
      cand_all++;
      len_all[std::min(c.len, W)]++;
      reason_all[c.reason]++;
      fb_hist[std::min(fb, W)]++;
      if (!eligible && c.len > fb) cand_zero_taken_longer++;
      if (eligible) {
        cand_elig++;
        len_elig[std::min(c.len, W)]++;
        gain_elig[std::min(gain, W)]++;
        cross_hist[std::min(c.crossings, cfg.max_taken)]++;
        reason_elig[c.reason]++;
        reason_len_sum[c.reason] += c.len;
        reason_gain_sum[c.reason] += gain;
        gain_sum_elig += gain;
        len_sum_elig += c.len;
        taken_pcs.clear();
        std::array<uint64_t, 1024> lines;
        unsigned line_count = 0;
        for (unsigned j = 0; j < c.len; j++) {
          if (j + 1 < c.len && is_taken_branch(buf[j])) taken_pcs.push_back(buf[j].ip);
          uint64_t line = buf[j].ip / 64;
          if (std::find(lines.begin(), lines.begin() + line_count, line) == lines.begin() + line_count)
            lines[line_count++] = line;
        }
        line_hist[line_count]++;
        uint64_t key = c.sig;
        // Resolve hash collisions using the full trace identity.
        auto it = traces.find(key);
        while (it != traces.end() &&
               (it->second.start != s_ip || it->second.last != buf[c.len - 1].ip ||
                it->second.len != c.len || it->second.taken_pcs != taken_pcs)) {
          key = mix(key, 0xd1b54a32d192ed03ULL);
          it = traces.find(key);
        }
        if (it == traces.end()) {
          if (cfg.max_trace_stats && traces.size() >= cfg.max_trace_stats)
            throw std::runtime_error("Too many distinct traces; increase --max-trace-stats in Slurm");
          TraceStat stat;
          stat.start = s_ip; stat.last = buf[c.len - 1].ip;
          stat.len = c.len; stat.gain = gain; stat.taken_pcs = taken_pcs;
          it = traces.emplace(key, std::move(stat)).first;
        }
        it->second.count++;
      }
      units++;
      delivered_hist[unit_len]++;
      if (admit) { cand_admit++; units_tc++; instr_tc += unit_len; }
    }

    // 3) 按提交顺序消费这一单元：更新稳定表、基线切分和基础统计
    for (unsigned k = 0; k < unit_len; k++) {
      const Instr in = buf.front();
      buf.pop_front();
      if (in.kind == COND) {
        bool st = bias.stable(in.ip, in.taken);
        if (stats_on) { n_cond++; if (st) n_cond_stable++; }
        bias.update(in.ip, in.taken);
      }
      if (stats_on) {
        n_instr++;
        n_kind[in.kind]++;
        if (is_taken_branch(in)) n_taken++;
        base.push(in);
      }
    }
  }

  {
    std::ofstream histogram(cfg.out + "/supply_hist.csv");
    histogram << "instructions_per_cycle,cycles_tc_ideal\n";
    for (unsigned n = 1; n <= W; n++) histogram << n << ',' << delivered_hist[n] << '\n';
    std::ofstream lines(cfg.out + "/cache_lines_hist.csv");
    lines << "distinct_64b_lines,eligible_candidates\n";
    for (unsigned n = 1; n <= W; n++) lines << n << ',' << line_hist[n] << '\n';
  }
  base.finish();
  rd.finish(cfg.max_instr != 0 && read_measured == cfg.max_instr);

  if (cfg.max_instr && n_instr != cfg.max_instr)
    throw std::runtime_error("Trace is shorter than requested measurement");

  if (n_instr == 0) { std::fprintf(stderr, "没有统计到指令（预热太长或 trace 为空）\n"); return 1; }

  // ---------------- 容量与 Δ 分析 ----------------
  struct Row { uint64_t count, benefit, instr; unsigned gain; uint64_t start; };
  std::vector<Row> rows;
  rows.reserve(traces.size());
  for (auto& kv : traces) {
    const auto& t = kv.second;
    rows.push_back({t.count, t.count * t.gain, t.count * t.len, t.gain, t.start});
  }
  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.benefit > b.benefit; });

  // 容量曲线：只计入收益 >= Δ 且出现 >= P 次的 trace
  uint64_t tot_benefit = 0, tot_instr_cov = 0, n_hot = 0;
  for (auto& r : rows) if (r.gain >= cfg.delta && r.count >= cfg.P) { tot_benefit += r.benefit; tot_instr_cov += r.instr; n_hot++; }
  std::vector<uint64_t> marks = {64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
  std::vector<double> pct = {0.5, 0.8, 0.9, 0.95, 0.99};
  std::vector<uint64_t> need(pct.size(), 0);
  {
    FILE* f = std::fopen((cfg.out + "/capacity_curve.csv").c_str(), "w");
    std::fprintf(f, "entries,cum_benefit_frac,cum_instr_frac\n");
    uint64_t cb = 0, ci = 0, k = 0;
    size_t mi = 0;
    for (auto& r : rows) {
      if (!(r.gain >= cfg.delta && r.count >= cfg.P)) continue;
      cb += r.benefit; ci += r.instr; k++;
      double fb_ = tot_benefit ? (double)cb / tot_benefit : 0, fi = tot_instr_cov ? (double)ci / tot_instr_cov : 0;
      for (size_t p = 0; p < pct.size(); p++) if (!need[p] && fb_ >= pct[p]) need[p] = k;
      bool is_mark = (mi < marks.size() && k == marks[mi]);
      if (is_mark) mi++;
      if (k <= 64 || is_mark || (k & (k - 1)) == 0 || k % 1024 == 0) std::fprintf(f, "%" PRIu64 ",%.6f,%.6f\n", k, fb_, fi);
    }
    std::fprintf(f, "%" PRIu64 ",%.6f,%.6f\n", k, tot_benefit ? 1.0 : 0.0, tot_instr_cov ? 1.0 : 0.0);
    std::fclose(f);
  }
  auto coverage_at = [&](uint64_t entries) {
    uint64_t cb = 0, k = 0;
    for (auto& r : rows) {
      if (!(r.gain >= cfg.delta && r.count >= cfg.P)) continue;
      if (k == entries) break;
      cb += r.benefit; k++;
    }
    return tot_benefit ? (double)cb / tot_benefit : 0.0;
  };

  // 同一起点多条 trace（只按起点 PC 索引时的冲突）
  uint64_t conflict_benefit = 0, best_only_benefit = 0, n_starts = 0, n_starts_multi = 0;
  {
    std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> by_start;  // start -> (sum, max)
    std::unordered_map<uint64_t, unsigned> nsig;
    for (auto& r : rows) {
      if (!(r.gain >= cfg.delta && r.count >= cfg.P)) continue;
      auto& e = by_start[r.start];
      e.first += r.benefit; e.second = std::max(e.second, r.benefit);
      nsig[r.start]++;
    }
    n_starts = by_start.size();
    for (auto& kv : by_start) {
      best_only_benefit += kv.second.second;
      if (nsig[kv.first] > 1) { n_starts_multi++; conflict_benefit += kv.second.first; }
    }
  }

  // Δ 曲线：同一次运行内的近似（候选集合按 --delta 的切分得到）
  {
    FILE* f = std::fopen((cfg.out + "/delta_curve.csv").c_str(), "w");
    std::fprintf(f, "delta,kept_traces_frac,kept_occurrence_frac,kept_benefit_frac,distinct_traces,entries_for_90pct\n");
    uint64_t all_occ = 0, all_ben = 0;
    for (auto& r : rows) if (r.count >= cfg.P) { all_occ += r.count; all_ben += r.benefit; }
    uint64_t all_n = 0;
    for (auto& r : rows) if (r.count >= cfg.P) all_n++;
    for (unsigned d = 0; d <= W; d++) {
      uint64_t occ = 0, ben = 0, n = 0;
      for (auto& r : rows) if (r.count >= cfg.P && r.gain >= d) { occ += r.count; ben += r.benefit; n++; }
      uint64_t cb = 0, k = 0, need90 = 0;
      for (auto& r : rows) {
        if (!(r.count >= cfg.P && r.gain >= d)) continue;
        cb += r.benefit; k++;
        if (!need90 && ben && (double)cb / ben >= 0.9) { need90 = k; break; }
      }
      std::fprintf(f, "%u,%.6f,%.6f,%.6f,%" PRIu64 ",%" PRIu64 "\n", d, all_n ? (double)n / all_n : 0,
                   all_occ ? (double)occ / all_occ : 0, all_ben ? (double)ben / all_ben : 0, n, need90);
    }
    std::fclose(f);
  }

  // 直方图
  {
    FILE* f = std::fopen((cfg.out + "/length_hist.csv").c_str(), "w");
    std::fprintf(f, "length,first_block,candidates_all,candidates_eligible\n");
    for (unsigned l = 1; l <= W; l++)
      std::fprintf(f, "%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n", l, fb_hist[l], len_all[l], len_elig[l]);
    std::fclose(f);
    f = std::fopen((cfg.out + "/gain_hist.csv").c_str(), "w");
    std::fprintf(f, "gain,candidates_eligible\n");
    for (unsigned g = 0; g <= W; g++) std::fprintf(f, "%u,%" PRIu64 "\n", g, gain_elig[g]);
    std::fclose(f);
    f = std::fopen((cfg.out + "/end_reason.csv").c_str(), "w");
    std::fprintf(f, "reason,candidates_all,candidates_eligible,eligible_mean_len,eligible_mean_gain\n");
    for (unsigned r = 0; r < NUM_REASON; r++)
      std::fprintf(f, "%s,%" PRIu64 ",%" PRIu64 ",%.3f,%.3f\n", reason_name[r], reason_all[r], reason_elig[r],
                   reason_elig[r] ? (double)reason_len_sum[r] / reason_elig[r] : 0,
                   reason_elig[r] ? (double)reason_gain_sum[r] / reason_elig[r] : 0);
    std::fclose(f);
    f = std::fopen((cfg.out + "/crossings_hist.csv").c_str(), "w");
    std::fprintf(f, "taken_crossings,candidates_eligible\n");
    for (unsigned k = 1; k <= cfg.max_taken; k++) std::fprintf(f, "%u,%" PRIu64 "\n", k, cross_hist[k]);
    std::fclose(f);
  }

  // ---------------- 汇总 ----------------
  uint64_t n_branch = 0;
  for (unsigned k = 1; k < NUM_KIND; k++) n_branch += n_kind[k];
  auto ratio = [](double a, double b) { return b ? a / b : 0.0; };

  FILE* s = std::fopen((cfg.out + "/summary.txt").c_str(), "w");
  for (FILE* o : {stdout, s}) {
    std::fprintf(o, "== 配置 ==\n");
    std::fprintf(o, "trace=%s W=%u max_taken=%u fetch_bytes=%u aligned=%d bias_entries=%u ctr_bits=%u T=%u delta=%u P=%u warmup=%" PRIu64 "\n",
                 cfg.trace.c_str(), W, cfg.max_taken, cfg.fetch_bytes, cfg.aligned ? 1 : 0, cfg.bias_entries,
                 cfg.ctr_bits, cfg.T, cfg.delta, cfg.P, cfg.warmup);
    std::fprintf(o, "\n== 代码流 ==\n");
    std::fprintf(o, "统计指令数                 %" PRIu64 "\n", n_instr);
    std::fprintf(o, "分支数 / taken 分支数      %" PRIu64 " / %" PRIu64 "\n", n_branch, n_taken);
    for (unsigned k = 1; k < NUM_KIND; k++)
      std::fprintf(o, "  %-14s %" PRIu64 "\n", kind_name[k], n_kind[k]);
    std::fprintf(o, "基本块平均长度（指令/分支） %.3f\n", ratio(n_instr, n_branch));
    std::fprintf(o, "taken 间距（指令/taken）    %.3f\n", ratio(n_instr, n_taken));
    std::fprintf(o, "条件分支中稳定的比例       %.4f\n", ratio(n_cond_stable, n_cond));
    std::fprintf(o, "\n== 理想供指（完美预测，不含 cache miss）==\n");
    std::fprintf(o, "普通取指块平均长度          %.3f\n", ratio(n_instr, base.blocks));
    std::fprintf(o, "1-taken 前端 指令/拍        %.3f\n", ratio(n_instr, base.cycles[1]));
    std::fprintf(o, "2-taken 前端 指令/拍        %.3f\n", ratio(n_instr, base.cycles[2]));
    std::fprintf(o, "无限容量 trace cache 指令/拍 %.3f   （trace 命中拍占比 %.4f，trace 送出指令占比 %.4f）\n",
                 ratio(n_instr, units), ratio(units_tc, units), ratio(instr_tc, n_instr));
    std::fprintf(o, "\n== 候选 trace ==\n");
    std::fprintf(o, "候选总数                   %" PRIu64 "\n", cand_all);
    std::fprintf(o, "合格（至少跨过 1 个 taken） %" PRIu64 "  (%.4f)\n", cand_elig, ratio(cand_elig, cand_all));
    std::fprintf(o, "收益 >= Δ 而交付            %" PRIu64 "  (%.4f)\n", cand_admit, ratio(cand_admit, cand_all));
    std::fprintf(o, "未跨 taken 但比首块长        %" PRIu64 "\n", cand_zero_taken_longer);
    std::fprintf(o, "合格候选平均长度 / 平均收益  %.3f / %.3f\n", ratio(len_sum_elig, cand_elig), ratio(gain_sum_elig, cand_elig));
    std::fprintf(o, "结束原因（合格候选）:\n");
    for (unsigned r = 0; r < NUM_REASON; r++)
      std::fprintf(o, "  %-14s %10" PRIu64 "  %.4f  平均长度 %.2f  平均收益 %.2f\n", reason_name[r], reason_elig[r],
                   ratio(reason_elig[r], cand_elig), ratio(reason_len_sum[r], reason_elig[r]),
                   ratio(reason_gain_sum[r], reason_elig[r]));
    std::fprintf(o, "\n== 容量（收益 >= Δ 且出现 >= P 次）==\n");
    std::fprintf(o, "不同 trace 数（热）         %" PRIu64 "   （全部合格不同 trace %zu）\n", n_hot, rows.size());
    for (size_t p = 0; p < pct.size(); p++)
      std::fprintf(o, "覆盖 %.0f%% 收益需要的项数     %" PRIu64 "\n", pct[p] * 100, need[p]);
    for (uint64_t e : {512ULL, 1024ULL, 2048ULL, 4096ULL})
      std::fprintf(o, "%5" PRIu64 " 项可覆盖的收益比例     %.4f\n", e, coverage_at(e));
    std::fprintf(o, "起点 PC 数 / 有多条 trace 的起点 %" PRIu64 " / %" PRIu64 "\n", n_starts, n_starts_multi);
    std::fprintf(o, "多 trace 起点占的收益比例    %.4f\n", ratio(conflict_benefit, tot_benefit));
    std::fprintf(o, "只按起点 PC 索引可保留的收益 %.4f\n", ratio(best_only_benefit, tot_benefit));
  }
  std::fclose(s);

  // 机器可读的汇总，供 summarize.py 汇总多个 benchmark
  FILE* kv = std::fopen((cfg.out + "/summary_kv.csv").c_str(), "w");
  std::fprintf(kv, "key,value\n");
  auto put = [&](const char* k, double v) { std::fprintf(kv, "%s,%.6f\n", k, v); };
  put("instructions", n_instr);
  put("warmup_instructions", cfg.warmup);
  put("cycles_1taken", base.cycles[1]);
  put("cycles_2taken", base.cycles[2]);
  put("cycles_tc_ideal", units);
  put("branches", n_branch);
  put("taken_branches", n_taken);
  put("conditional_branches", n_cond);
  for (unsigned k = 1; k < NUM_KIND; k++) {
    std::string key = std::string("branches_") + kind_name[k];
    put(key.c_str(), n_kind[k]);
  }
  put("eligible_candidates", cand_elig);
  put("eligible_total_gain", gain_sum_elig);
  put("hot_total_benefit", tot_benefit);
  put("tc_instructions", instr_tc);
  put("width", W);
  put("tc_vs_1taken", ratio(base.cycles[1], units));
  put("tc_vs_2taken", ratio(base.cycles[2], units));
  put("utilization_1taken", ratio(n_instr, W * base.cycles[1]));
  put("utilization_2taken", ratio(n_instr, W * base.cycles[2]));
  put("utilization_tc_ideal", ratio(n_instr, W * units));
  put("eligible_at_most_2_lines_frac", ratio(line_hist[1] + (W >= 2 ? line_hist[2] : 0), cand_elig));
  put("bb_len", ratio(n_instr, n_branch));
  put("taken_distance", ratio(n_instr, n_taken));
  put("cond_stable_frac", ratio(n_cond_stable, n_cond));
  put("supply_1taken", ratio(n_instr, base.cycles[1]));
  put("supply_2taken", ratio(n_instr, base.cycles[2]));
  put("supply_tc_ideal", ratio(n_instr, units));
  put("tc_instr_frac", ratio(instr_tc, n_instr));
  put("eligible_frac", ratio(cand_elig, cand_all));
  put("eligible_mean_len", ratio(len_sum_elig, cand_elig));
  put("eligible_mean_gain", ratio(gain_sum_elig, cand_elig));
  for (unsigned r = 0; r < NUM_REASON; r++) {
    std::string k = std::string("reason_") + reason_name[r];
    put(k.c_str(), ratio(reason_elig[r], cand_elig));
  }
  put("hot_traces", n_hot);
  for (size_t p = 0; p < pct.size(); p++) {
    std::string k = "entries_for_" + std::to_string((int)(pct[p] * 100)) + "pct";
    put(k.c_str(), need[p]);
  }
  for (uint64_t e : {512ULL, 1024ULL, 2048ULL, 4096ULL}) {
    std::string k = "coverage_at_" + std::to_string(e);
    put(k.c_str(), coverage_at(e));
  }
  put("multi_trace_start_benefit_frac", ratio(conflict_benefit, tot_benefit));
  put("pc_index_kept_benefit_frac", ratio(best_only_benefit, tot_benefit));
  std::fclose(kv);
  return 0;
}

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "tc_offline: %s\n", e.what());
    return 1;
  }
}
