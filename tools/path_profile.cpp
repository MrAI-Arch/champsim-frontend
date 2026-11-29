// Top-1 / top-2 whole-path coverage and correct-prefix opportunity profiling.
// This is a capacity/coverage study; opportunity length is not instructions/cycle.
#include "trace_common.h"
#include <iomanip>
#include <iostream>
#include <queue>
#include <numeric>

namespace {

constexpr uint32_t NO_PATH = std::numeric_limits<uint32_t>::max();

struct Config {
  std::string trace, register_map, out = "path_out";
  unsigned width = 16, max_taken = 5, fetch_bytes = 64, P = 2;
  unsigned bias_entries = 4096, ctr_bits = 4, T = 15;
  uint64_t warmup = 0, max_instr = 0, max_paths = 3000000;
};

enum Stop { WIDTH, TAKEN_CAP, INDIRECT, RETURN, OTHER, EOF_STOP, STOP_COUNT };
const char* stop_name[] = {"width", "taken_cap", "indirect", "return", "other_branch", "interval_end"};

struct Path {
  std::vector<uint64_t> pcs;
  uint64_t taken_mask = 0;  // Internal outcomes only; the last instruction's exit is excluded.
  uint32_t anchor = 0;
  uint64_t measured_count = 0, learned_count = 0;
  std::vector<std::pair<unsigned, uint64_t>> first_blocks;
};

struct Anchor {
  uint64_t pc = 0, measured_count = 0;
  std::vector<uint32_t> paths;
  uint32_t first = NO_PATH, second = NO_PATH;
};

struct Totals {
  uint64_t top1_hits = 0, top2_hits = 0, budget16_hits = 0;
  uint64_t top1_prefix = 0, top2_prefix = 0, budget16_prefix = 0;
  uint64_t top1_opportunity = 0, top2_opportunity = 0, budget16_opportunity = 0;
  uint64_t top1_slots = 0, top2_slots = 0, unshared_slots = 0, common_slots = 0;
  uint64_t second_only_hits = 0, both_available = 0, cold = 0;
};

unsigned common_prefix(const Path& a, const Path& b) {
  const unsigned n = std::min(a.pcs.size(), b.pcs.size());
  unsigned length = 0;
  for (unsigned i = 0; i < n; i++) {
    if (a.pcs[i] != b.pcs[i]) break;
    length++;
    // The branch itself is common even when the successors differ.
    if (i + 1 < n && ((a.taken_mask ^ b.taken_mask) & (uint64_t{1} << i))) break;
  }
  return length;
}

std::pair<unsigned, unsigned> allocate_slots(unsigned a, unsigned b, unsigned common, unsigned budget) {
  if (!b) return {std::min(a, budget), 0};
  if (budget <= common) return {budget, budget};
  unsigned available = budget - common;
  unsigned x = std::min(a - common, (available + 1) / 2);
  unsigned y = std::min(b - common, available / 2);
  unsigned remaining = available - x - y;
  unsigned extra = std::min(a - common - x, remaining);
  x += extra; remaining -= extra;
  y += std::min(b - common - y, remaining);
  return {common + x, common + y};
}

void accumulate(Totals& total, const std::vector<Path>& paths, const Path& actual,
                uint32_t first, uint32_t second, unsigned first_block, unsigned budget,
                uint64_t occurrences = 1) {
  unsigned a = 0, b = 0, common = 0, prefix1 = 0, prefix2 = 0;
  if (first != NO_PATH) {
    a = paths[first].pcs.size();
    prefix1 = common_prefix(actual, paths[first]);
  }
  if (second != NO_PATH) {
    b = paths[second].pcs.size();
    prefix2 = common_prefix(actual, paths[second]);
    common = common_prefix(paths[first], paths[second]);
    total.both_available += occurrences;
  }
  auto allocation = allocate_slots(a, b, common, budget);
  const unsigned best = std::max(prefix1, prefix2);
  const unsigned bounded = std::max(std::min(prefix1, allocation.first), std::min(prefix2, allocation.second));
  const unsigned length = actual.pcs.size();
  total.top1_hits += occurrences * (prefix1 >= length);
  total.top2_hits += occurrences * (best >= length);
  total.budget16_hits += occurrences * (bounded >= length);
  total.second_only_hits += occurrences * (prefix1 < length && best >= length);
  total.top1_prefix += occurrences * prefix1;
  total.top2_prefix += occurrences * best;
  total.budget16_prefix += occurrences * bounded;
  total.top1_opportunity += occurrences * std::max(first_block, prefix1);
  total.top2_opportunity += occurrences * std::max(first_block, best);
  total.budget16_opportunity += occurrences * std::max(first_block, bounded);
  total.top1_slots += occurrences * a;
  total.top2_slots += occurrences * (a + b - common);
  total.unshared_slots += occurrences * (a + b);
  total.common_slots += occurrences * common;
  total.cold += occurrences * (first == NO_PATH);
}

struct Profile {
  const Config& cfg;
  std::vector<Path> paths;
  std::vector<Anchor> anchors;
  std::unordered_map<uint64_t, uint32_t> path_map, anchor_map;
  using Pending = std::pair<uint64_t, uint32_t>;
  std::priority_queue<Pending, std::vector<Pending>, std::greater<Pending>> pending;

  explicit Profile(const Config& config) : cfg(config) {}

  uint32_t intern(Path path) {
    uint64_t key = mix(0, path.pcs.size());
    for (auto pc : path.pcs) key = mix(key, pc);
    key = mix(key, path.taken_mask);
    auto found = path_map.find(key);
    while (found != path_map.end()) {
      const auto& old = paths[found->second];
      if (old.pcs == path.pcs && old.taken_mask == path.taken_mask) return found->second;
      key = mix(key, 0xd1b54a32d192ed03ULL);
      found = path_map.find(key);
    }
    if (cfg.max_paths && paths.size() >= cfg.max_paths)
      throw std::runtime_error("Path dictionary limit exceeded; increase --max-paths in Slurm");
    uint64_t pc = path.pcs.front();
    auto anchor = anchor_map.find(pc);
    if (anchor == anchor_map.end()) {
      uint32_t id = anchors.size();
      Anchor state; state.pc = pc;
      anchors.push_back(std::move(state));
      anchor = anchor_map.emplace(pc, id).first;
    }
    path.anchor = anchor->second;
    uint32_t id = paths.size();
    paths.push_back(std::move(path));
    anchors[anchor->second].paths.push_back(id);
    path_map.emplace(key, id);
    return id;
  }

  bool better(uint32_t a, uint32_t b) const {
    return b == NO_PATH || paths[a].learned_count > paths[b].learned_count ||
           (paths[a].learned_count == paths[b].learned_count && a < b);
  }

  void train_until(uint64_t consumed) {
    while (!pending.empty() && pending.top().first <= consumed) {
      const auto id = pending.top().second;
      pending.pop();
      auto& path = paths[id];
      path.learned_count++;
      if (path.learned_count < cfg.P) continue;
      auto& anchor = anchors[path.anchor];
      if (id == anchor.first) continue;
      if (id == anchor.second) {
        if (better(id, anchor.first)) std::swap(anchor.first, anchor.second);
      } else if (better(id, anchor.first)) {
        anchor.second = anchor.first;
        anchor.first = id;
      } else if (better(id, anchor.second)) {
        anchor.second = id;
      }
    }
  }
};

double ratio(double a, double b) { return b ? a / b : 0.; }

void put_totals(std::ostream& stream, const std::string& name, const Totals& total, uint64_t samples) {
  auto put = [&](const char* key, double value) { stream << name << '_' << key << ',' << value << '\n'; };
  put("top1_full_hits", total.top1_hits);
  put("top2_full_hits", total.top2_hits);
  put("top2_budget_full_hits", total.budget16_hits);
  put("top1_full_coverage", ratio(total.top1_hits, samples));
  put("top2_full_coverage", ratio(total.top2_hits, samples));
  put("top2_budget_full_coverage", ratio(total.budget16_hits, samples));
  put("top1_correct_prefix_sum", total.top1_prefix);
  put("top2_correct_prefix_sum", total.top2_prefix);
  put("top2_budget_correct_prefix_sum", total.budget16_prefix);
  put("top1_correct_prefix_mean", ratio(total.top1_prefix, samples));
  put("top2_correct_prefix_mean", ratio(total.top2_prefix, samples));
  put("top2_budget_correct_prefix_mean", ratio(total.budget16_prefix, samples));
  put("top1_opportunity_sum", total.top1_opportunity);
  put("top2_opportunity_sum", total.top2_opportunity);
  put("top2_budget_opportunity_sum", total.budget16_opportunity);
  put("top1_opportunity_mean", ratio(total.top1_opportunity, samples));
  put("top2_opportunity_mean", ratio(total.top2_opportunity, samples));
  put("top2_budget_opportunity_mean", ratio(total.budget16_opportunity, samples));
  put("top1_storage_slots_sum", total.top1_slots);
  put("top2_storage_slots_sum", total.top2_slots);
  put("top2_unshared_storage_slots_sum", total.unshared_slots);
  put("top2_common_prefix_slots_sum", total.common_slots);
  put("top1_storage_slots_mean", ratio(total.top1_slots, samples));
  put("top2_storage_slots_mean", ratio(total.top2_slots, samples));
  put("top2_unshared_storage_slots_mean", ratio(total.unshared_slots, samples));
  put("top2_common_prefix_slots_mean", ratio(total.common_slots, samples));
  put("second_path_only_hits", total.second_only_hits);
  put("second_path_only_fraction", ratio(total.second_only_hits, samples));
  put("two_paths_available_fraction", ratio(total.both_available, samples));
  put("cold_fraction", ratio(total.cold, samples));
}

int run(int argc, char** argv) {
  Config cfg;
  for (int i = 1; i < argc; i++) {
    const std::string key = argv[i];
    auto value = [&]() -> std::string {
      if (++i >= argc) throw std::runtime_error("Missing value for " + key);
      return argv[i];
    };
    if (key == "--trace") cfg.trace = value();
    else if (key == "--register-map") cfg.register_map = value();
    else if (key == "--out") cfg.out = value();
    else if (key == "--width") cfg.width = std::stoul(value());
    else if (key == "--max-taken") cfg.max_taken = std::stoul(value());
    else if (key == "--fetch-bytes") cfg.fetch_bytes = std::stoul(value());
    else if (key == "--P") cfg.P = std::stoul(value());
    else if (key == "--bias-entries") cfg.bias_entries = std::stoul(value());
    else if (key == "--ctr-bits") cfg.ctr_bits = std::stoul(value());
    else if (key == "--T") cfg.T = std::stoul(value());
    else if (key == "--warmup") cfg.warmup = std::stoull(value());
    else if (key == "--max-instr") cfg.max_instr = std::stoull(value());
    else if (key == "--max-paths") cfg.max_paths = std::stoull(value());
    else if (key == "--help" || key == "-h") {
      std::puts("path_profile --trace FILE --out DIR [--register-map FILE] [--warmup N]\n"
                "  --max-instr N --width 16 --max-taken 5 --P 2 --max-paths 3000000\n"
                "Whole-path top-1/top-2 coverage and useful prefixes; no timing/supply claim.");
      return 0;
    } else throw std::runtime_error("Unknown option: " + key);
  }
  if (cfg.trace.empty() || !cfg.width || cfg.width > 64 || !cfg.max_taken || !cfg.P ||
      !cfg.fetch_bytes || (cfg.fetch_bytes & (cfg.fetch_bytes - 1)) ||
      cfg.ctr_bits == 0 || cfg.ctr_bits > 8 || cfg.T > (1u << cfg.ctr_bits) - 1)
    throw std::runtime_error("Invalid configuration (width must be 1..64)");
  if (cfg.max_instr > std::numeric_limits<uint64_t>::max() - cfg.warmup)
    throw std::runtime_error("Instruction count overflow");
  std::filesystem::create_directories(cfg.out);
  load_register_map(cfg.register_map);
  Reader reader(cfg.trace);
  Profile profile(cfg);
  BiasTable bias(cfg.bias_entries, cfg.ctr_bits, cfg.T);
  BaselineSeg baseline(cfg.width, cfg.fetch_bytes, true);
  std::deque<Instr> buffer;
  uint64_t read = 0, consumed = 0, measured = 0, samples = 0;
  uint64_t window_length_sum = 0, first_block_sum = 0, stable_opportunity_sum = 0;
  uint64_t windows_with_unstable = 0, multiple_unstable = 0, conditional_sum = 0;
  std::array<uint64_t, STOP_COUNT> stop_counts{};
  std::vector<uint64_t> length_hist(cfg.width + 1), unstable_hist(cfg.width + 1);
  Totals online;
  auto fill = [&]() {
    Instr instruction;
    while (buffer.size() < cfg.width && (!cfg.max_instr || read < cfg.warmup + cfg.max_instr) && reader.next(instruction)) {
      buffer.push_back(instruction);
      read++;
    }
  };
  while (!cfg.max_instr || measured < cfg.max_instr) {
    fill();
    if (buffer.empty()) break;
    profile.train_until(consumed);
    const bool stats = consumed >= cfg.warmup;
    uint64_t start = buffer.front().ip;
    uint64_t window_end = (start & ~(uint64_t(cfg.fetch_bytes) - 1)) + cfg.fetch_bytes;
    unsigned first_block = 0;
    bool previous_taken = false;
    for (const auto& instruction : buffer) {
      if (first_block && (previous_taken || instruction.ip >= window_end || instruction.ip < start)) break;
      first_block++;
      if (first_block == cfg.width) break;
      previous_taken = is_taken_branch(instruction);
    }
    // The common anchor stream restarts exactly at the ROI boundary.
    unsigned consume = first_block;
    if (!stats) consume = std::min<uint64_t>(consume, cfg.warmup - consumed);

    Path path;
    path.pcs.reserve(cfg.width);
    unsigned taken = 0, unstable = 0, conditionals = 0;
    Stop stop = EOF_STOP;
    for (const auto& instruction : buffer) {
      const unsigned index = path.pcs.size();
      path.pcs.push_back(instruction.ip);
      if (is_taken_branch(instruction)) { path.taken_mask |= uint64_t{1} << index; taken++; }
      if (instruction.kind == COND) {
        conditionals++;
        unstable += !bias.stable(instruction.ip, instruction.taken);
      }
      if (instruction.kind == IND || instruction.kind == ICALL) { stop = INDIRECT; break; }
      if (instruction.kind == RET) { stop = RETURN; break; }
      if (instruction.kind == OTHER_BR) { stop = OTHER; break; }
      if (taken >= cfg.max_taken) { stop = TAKEN_CAP; break; }
      if (path.pcs.size() == cfg.width) { stop = WIDTH; break; }
    }
    const unsigned length = path.pcs.size();
    // Exit after the last instruction is not part of this fetch window's identity.
    path.taken_mask &= length == 1 ? 0 : ((uint64_t{1} << (length - 1)) - 1);
    uint32_t id = profile.intern(std::move(path));
    auto& actual = profile.paths[id];
    auto& anchor = profile.anchors[actual.anchor];
    if (stats) {
      samples++;
      actual.measured_count++;
      anchor.measured_count++;
      bool recorded = false;
      for (auto& entry : actual.first_blocks) if (entry.first == first_block) { entry.second++; recorded = true; break; }
      if (!recorded) actual.first_blocks.push_back({first_block, 1});
      accumulate(online, profile.paths, actual, anchor.first, anchor.second, first_block, cfg.width);
      window_length_sum += length;
      first_block_sum += first_block;
      windows_with_unstable += unstable > 0;
      multiple_unstable += unstable > 1;
      conditional_sum += conditionals;
      stop_counts[stop]++;
      length_hist[length]++;
      unstable_hist[unstable]++;

      unsigned stable_length = 0, stable_taken = 0;
      bool last_stable_taken = false;
      for (const auto& instruction : buffer) {
        stable_length++;
        last_stable_taken = false;
        if (instruction.kind == COND && !bias.stable(instruction.ip, instruction.taken)) break;
        if (instruction.kind == IND || instruction.kind == ICALL || instruction.kind == RET || instruction.kind == OTHER_BR) break;
        if (is_taken_branch(instruction)) { stable_taken++; last_stable_taken = true; }
        if (stable_taken >= cfg.max_taken || stable_length == cfg.width) break;
      }
      const unsigned crossings = stable_taken - (last_stable_taken ? 1 : 0);
      stable_opportunity_sum += std::max(first_block, crossings ? stable_length : 0);
    }
    // Learning is delayed until the entire sampled path has actually been consumed.
    profile.pending.push({consumed + length, id});
    for (unsigned i = 0; i < consume; i++) {
      const auto instruction = buffer.front();
      buffer.pop_front();
      if (instruction.kind == COND) bias.update(instruction.ip, instruction.taken);
      if (stats) { baseline.push(instruction); measured++; }
      consumed++;
    }
  }
  baseline.finish();
  reader.finish(cfg.max_instr != 0 && read == cfg.warmup + cfg.max_instr);
  if (consumed < cfg.warmup || !measured || (cfg.max_instr && measured != cfg.max_instr))
    throw std::runtime_error("Trace shorter than requested warmup/measurement");
  if (!samples) throw std::runtime_error("No measured anchors");

  Totals oracle;
  std::ofstream anchor_csv(cfg.out + "/anchor_summary.csv");
  anchor_csv << std::setprecision(12)
             << "start_pc,occurrences,distinct_paths,top1_coverage,top2_coverage,top2_budget_coverage,"
                "top1_prefix_mean,top2_prefix_mean,top2_budget_prefix_mean,top1_length,top2_length,shared_prefix,unique_slots\n";
  std::vector<uint32_t> order(profile.anchors.size());
  std::iota(order.begin(), order.end(), 0);
  std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
    return profile.anchors[a].measured_count > profile.anchors[b].measured_count ||
           (profile.anchors[a].measured_count == profile.anchors[b].measured_count && profile.anchors[a].pc < profile.anchors[b].pc);
  });
  std::ofstream examples(cfg.out + "/path_examples.csv");
  examples << "start_pc,rank,occurrences,path_instructions,internal_taken_mask,path_pcs\n";
  uint64_t measured_starts = 0, measured_paths = 0;
  for (uint32_t anchor_id : order) {
    auto& anchor = profile.anchors[anchor_id];
    if (!anchor.measured_count) continue;
    measured_starts++;
    std::vector<uint32_t> ranked;
    for (auto id : anchor.paths) if (profile.paths[id].measured_count) ranked.push_back(id);
    measured_paths += ranked.size();
    std::sort(ranked.begin(), ranked.end(), [&](uint32_t a, uint32_t b) {
      if (profile.paths[a].measured_count != profile.paths[b].measured_count)
        return profile.paths[a].measured_count > profile.paths[b].measured_count;
      if (profile.paths[a].pcs != profile.paths[b].pcs) return profile.paths[a].pcs < profile.paths[b].pcs;
      return profile.paths[a].taken_mask < profile.paths[b].taken_mask;
    });
    const uint32_t first = ranked[0], second = ranked.size() > 1 ? ranked[1] : NO_PATH;
    Totals local;
    for (auto id : ranked) {
      const auto& actual = profile.paths[id];
      for (const auto& fb : actual.first_blocks) {
        accumulate(local, profile.paths, actual, first, second, fb.first, cfg.width, fb.second);
        accumulate(oracle, profile.paths, actual, first, second, fb.first, cfg.width, fb.second);
      }
    }
    unsigned a = profile.paths[first].pcs.size(), b = second == NO_PATH ? 0 : profile.paths[second].pcs.size();
    unsigned common = second == NO_PATH ? 0 : common_prefix(profile.paths[first], profile.paths[second]);
    anchor_csv << "0x" << std::hex << anchor.pc << std::dec << ',' << anchor.measured_count << ',' << ranked.size() << ','
               << ratio(local.top1_hits, anchor.measured_count) << ',' << ratio(local.top2_hits, anchor.measured_count) << ','
               << ratio(local.budget16_hits, anchor.measured_count) << ',' << ratio(local.top1_prefix, anchor.measured_count) << ','
               << ratio(local.top2_prefix, anchor.measured_count) << ',' << ratio(local.budget16_prefix, anchor.measured_count) << ','
               << a << ',' << b << ',' << common << ',' << a + b - common << '\n';
    if (measured_starts <= 100) for (unsigned rank = 0; rank < std::min<size_t>(2, ranked.size()); rank++) {
      const auto& path = profile.paths[ranked[rank]];
      examples << "0x" << std::hex << anchor.pc << std::dec << ',' << rank + 1 << ',' << path.measured_count << ','
               << path.pcs.size() << ",0x" << std::hex << path.taken_mask << ',';
      for (size_t i = 0; i < path.pcs.size(); i++) examples << (i ? " " : "") << "0x" << path.pcs[i];
      examples << std::dec << '\n';
    }
  }

  std::ofstream histogram(cfg.out + "/window_hist.csv");
  histogram << "value,window_length_count,unstable_branch_count\n";
  for (unsigned i = 0; i <= cfg.width; i++) histogram << i << ',' << length_hist[i] << ',' << unstable_hist[i] << '\n';
  std::ofstream stops(cfg.out + "/window_end_reason.csv");
  stops << "reason,windows,fraction\n";
  for (unsigned i = 0; i < STOP_COUNT; i++) stops << stop_name[i] << ',' << stop_counts[i] << ',' << ratio(stop_counts[i], samples) << '\n';

  std::ofstream summary(cfg.out + "/summary_kv.csv");
  if (!summary || !anchor_csv || !examples || !histogram || !stops)
    throw std::runtime_error("Cannot write output artifacts");
  summary << std::setprecision(17) << "key,value\n";
  auto put = [&](const char* key, double value) { summary << key << ',' << value << '\n'; };
  put("instructions", measured);
  put("warmup_instructions", cfg.warmup);
  put("width", cfg.width);
  put("anchors", samples);
  put("distinct_starts", measured_starts);
  put("distinct_paths", measured_paths);
  put("window_length_sum", window_length_sum);
  put("window_length_mean", ratio(window_length_sum, samples));
  put("first_block_sum", first_block_sum);
  put("first_block_mean", ratio(first_block_sum, samples));
  put("stable_opportunity_sum", stable_opportunity_sum);
  put("stable_opportunity_mean", ratio(stable_opportunity_sum, samples));
  put("windows_with_unstable_fraction", ratio(windows_with_unstable, samples));
  put("windows_multiple_unstable_fraction", ratio(multiple_unstable, samples));
  put("conditional_branches_per_window", ratio(conditional_sum, samples));
  put("cycles_1taken", baseline.cycles[1]);
  put("cycles_2taken", baseline.cycles[2]);
  put("supply_1taken", ratio(measured, baseline.cycles[1]));
  put("supply_2taken", ratio(measured, baseline.cycles[2]));
  for (unsigned i = 0; i < STOP_COUNT; i++) summary << "window_end_" << stop_name[i] << ',' << ratio(stop_counts[i], samples) << '\n';
  put_totals(summary, "oracle", oracle, samples);
  put_totals(summary, "online", online, samples);
  summary.flush();
  if (!summary) throw std::runtime_error("Failed writing summary");
  std::cout << "instructions=" << measured << " anchors=" << samples
            << " oracle coverage=" << ratio(oracle.top1_hits, samples) << "/" << ratio(oracle.top2_hits, samples)
            << " online coverage=" << ratio(online.top1_hits, samples) << "/" << ratio(online.top2_hits, samples)
            << " online correct-prefix=" << ratio(online.top1_prefix, samples) << "/" << ratio(online.top2_prefix, samples)
            << " (instructions/anchor, not IPC)\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try { return run(argc, argv); }
  catch (const std::exception& error) {
    std::fprintf(stderr, "path_profile: %s\n", error.what());
    return 1;
  }
}
