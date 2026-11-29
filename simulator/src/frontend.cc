/* SPDX-License-Identifier: Apache-2.0 */
#include "frontend.h"

#include <algorithm>
#include <fstream>
#include <numeric>
#include <sstream>
#include <stdexcept>

namespace champsim::frontend
{
model::model() { direction.fill(1); }

void model::configure(configuration value)
{
  if (!value.blocks_per_cycle || !value.ftq_size || !value.prediction_latency || !value.btb_latency || !value.l0_entries || !value.l1_entries
      || !value.indirect_entries || !value.indirect_ways || !value.indirect_targets || !value.ras_size
      || !value.jcache_entries || !value.jcache_ways || value.jcache_entries % value.jcache_ways || !value.stable_entries
      || !value.stable_threshold || value.stable_threshold > 15 || !value.training_entries || !value.training_threshold
      || !value.max_instructions || value.max_instructions > 16 || !value.max_taken)
    throw std::invalid_argument("Invalid decoupled frontend configuration");
  if (value.jcache_unbounded)
    value.jcache = true;
  if (value.two_path && !value.jcache_unbounded)
    throw std::invalid_argument("Ideal two-path requires --jcache-unbounded");
  if (value.jcache && !value.enabled)
    throw std::invalid_argument("Jcache requires the decoupled frontend");
  if ((value.l0_entries >= 4 && value.l0_entries % 4) || (value.l1_entries >= 8 && value.l1_entries % 8))
    throw std::invalid_argument("BTB entries must be divisible by their associativity");
  config = value;
  l0.resize(config.l0_entries);
  l1.resize(config.l1_entries);
  indirect.clear();
  indirect.resize(config.indirect_entries);
  bias.resize(config.stable_entries);
  cache.clear();
  unbounded_cache.clear();
  two_training.clear();
  two_unbounded_cache.clear();
  if (!config.jcache_unbounded)
    cache.resize(config.jcache_entries / config.jcache_ways);
}

void model::load_code(const std::string& filename)
{
  std::ifstream input(filename);
  if (!input)
    throw std::runtime_error("Cannot open static code map: " + filename);
  std::string line;
  std::getline(input, line);
  if (line != "pc\tsize\tbranch_type\trepeat" && line != "pc\tsize\tbranch_type")
    throw std::runtime_error("Expected static code header: pc<TAB>size<TAB>branch_type[<TAB>repeat]");
  while (std::getline(input, line)) {
    std::istringstream row(line);
    std::string pc;
    unsigned size, branch;
    if (!(row >> pc >> size >> branch) || !size || size > 15 || branch > NOT_BRANCH)
      throw std::runtime_error("Invalid static code row: " + line);
    unsigned repeat = 0;
    row >> repeat;
    add_code({std::stoull(pc, nullptr, 16), size, static_cast<branch_type>(branch), repeat != 0});
  }
}

void model::add_code(static_instruction value) { code.insert_or_assign(value.pc, value); }

std::optional<uint64_t> model::lookup_indirect(uint64_t pc, uint64_t history) const
{
  if (indirect.empty())
    return std::nullopt;
  const auto set_count = std::max(1u, config.indirect_entries / std::max(1u, config.indirect_ways));
  const auto set = static_cast<std::size_t>((pc >> 2) % set_count);
  const auto begin = indirect.begin() + static_cast<std::ptrdiff_t>(set * std::max(1u, config.indirect_ways));
  const auto remaining = indirect.size() - set * std::max(1u, config.indirect_ways);
  const auto end = begin + static_cast<std::ptrdiff_t>(std::min<std::size_t>(config.indirect_ways, remaining));
  const auto history_tag = history & 0xffffu;
  auto found = std::find_if(begin, end, [pc, history_tag](const auto& item) {
    return item.valid && item.pc == pc && item.history_tag == history_tag;
  });
  if (found != end)
    return found->target;
  found = std::find_if(begin, end, [pc](const auto& item) { return item.valid && item.pc == pc; });
  if (found != end)
    return found->target;
  return std::nullopt;
}

void model::update_indirect(const ooo_model_instr& instr)
{
  if (instr.branch != BRANCH_INDIRECT && instr.branch != BRANCH_INDIRECT_CALL)
    return;
  if (indirect.empty())
    return;
  const auto set_count = std::max(1u, config.indirect_entries / std::max(1u, config.indirect_ways));
  const auto set = static_cast<std::size_t>((instr.ip.to<uint64_t>() >> 2) % set_count);
  const auto way_count = std::max(1u, config.indirect_ways);
  const auto begin = indirect.begin() + static_cast<std::ptrdiff_t>(set * way_count);
  const auto remaining = indirect.size() - set * way_count;
  const auto end = begin + static_cast<std::ptrdiff_t>(std::min<std::size_t>(way_count, remaining));
  auto found = std::find_if(begin, end, [&](const auto& item) { return item.valid && item.pc == instr.ip.to<uint64_t>() && item.history_tag == instr.frontend_history_before; });
  if (found == end)
    found = std::find_if(begin, end, [](const auto& item) { return !item.valid; });
  if (found == end)
    found = std::min_element(begin, end, [](const auto& a, const auto& b) { return a.stamp < b.stamp; });
  *found = {instr.ip.to<uint64_t>(), instr.frontend_history_before & 0xffffu, instr.branch_target.to<uint64_t>(), ++stamp, true};
}

static_instruction model::instruction(uint64_t pc) const
{
  auto found = code.find(pc);
  if (found == code.end())
    throw std::runtime_error("Missing instruction PC in static code map: " + std::to_string(pc));
  return found->second;
}

std::optional<model::btb_entry> model::lookup_btb(uint64_t pc, bool& l0_hit)
{
  for (auto* table : {&l0, &l1}) {
    auto ways = std::min<std::size_t>(table == &l0 ? 4u : 8u, table->size());
    auto begin = table->begin() + static_cast<std::ptrdiff_t>(((pc >> 2) % (table->size() / ways)) * ways);
    auto end = begin + static_cast<std::ptrdiff_t>(ways);
    auto found = std::find_if(begin, end, [pc](const auto& entry) { return entry.valid && entry.pc == pc; });
    if (found != end) {
      found->stamp = ++stamp;
      l0_hit = table == &l0;
      return *found;
    }
  }
  return std::nullopt;
}

void model::update_btb(std::vector<btb_entry>& table, unsigned capacity, const ooo_model_instr& instr)
{
  auto pc = instr.ip.to<uint64_t>();
  auto ways = std::min<std::size_t>(&table == &l0 ? 4u : 8u, capacity);
  auto begin = table.begin() + static_cast<std::ptrdiff_t>(((pc >> 2) % (capacity / ways)) * ways);
  auto end = begin + static_cast<std::ptrdiff_t>(ways);
  auto it = std::find_if(begin, end, [pc](const auto& entry) { return !entry.valid || entry.pc == pc; });
  if (it == end)
    it = std::min_element(begin, end, [](const auto& a, const auto& b) { return a.stamp < b.stamp; });
  auto target = instr.branch_taken ? instr.branch_target.to<uint64_t>() : (it->valid && it->pc == pc ? it->target : 0);
  *it = {pc, target, ++stamp, instr.branch, true};
}

descriptor model::predict_one(uint64_t pc, bool internal, const descriptor* stored, std::optional<bool> direction_override,
                              std::optional<branch_type> branch_override)
{
  auto item = instruction(pc);
  descriptor result;
  result.pc = pc;
  result.fallthrough = pc + item.size;
  result.history_before = speculative.history;
  result.ras_before = speculative.ras;
  result.direction_index = static_cast<uint32_t>(((pc >> 2) ^ speculative.history) & (direction.size() - 1));
  result.internal = internal;
  bool l0_hit = false;
  auto found = lookup_btb(pc, l0_hit);
  result.btb_hit = found && found->target != 0;
  result.l0_hit = l0_hit;
  // Static bytes are available to the IFU, but an ordinary BPU discovers branch
  // locations and types only from previously resolved BTB entries.
  result.branch = stored ? stored->branch : (found ? found->branch : NOT_BRANCH);
  if (branch_override)
    result.branch = *branch_override;
  if (stored && internal) {
    result.target = stored->target;
    result.taken = stored->taken;
  } else if (result.branch != NOT_BRANCH && (found || stored)) {
    result.target = found && found->target ? found->target : stored ? stored->target : 0;
    if (!stored && (result.branch == BRANCH_INDIRECT || result.branch == BRANCH_INDIRECT_CALL)) {
      if (auto indirect_target = lookup_indirect(pc, speculative.history); indirect_target) {
        result.target = *indirect_target;
        result.btb_hit = true;
      }
    }
    result.taken = result.branch != BRANCH_CONDITIONAL && result.branch != BRANCH_OTHER;
    if (result.branch == BRANCH_CONDITIONAL || result.branch == BRANCH_OTHER)
      result.taken = direction[result.direction_index] >= 2;
    if (result.branch == BRANCH_RETURN) {
      result.ras_used = true;
      ++stats.ras_predictions;
      if (!speculative.ras.empty()) {
        result.target = speculative.ras.back();
        result.ras_hit = true;
        ++stats.ras_hits;
      } else {
        ++stats.ras_misses;
      }
    }
  }
  if (direction_override && (result.branch == BRANCH_CONDITIONAL || result.branch == BRANCH_OTHER))
    result.taken = *direction_override;
  advance_context(result);
  return result;
}

void model::advance_context(const descriptor& prediction)
{
  if (prediction.branch == NOT_BRANCH)
    return;
  speculative.history = (speculative.history << 1) | static_cast<uint64_t>(prediction.taken);
  if (prediction.taken && (prediction.branch == BRANCH_DIRECT_CALL || prediction.branch == BRANCH_INDIRECT_CALL)) {
    if (speculative.ras.size() == config.ras_size)
      speculative.ras.erase(speculative.ras.begin());
    speculative.ras.push_back(prediction.fallthrough);
  } else if (prediction.taken && prediction.branch == BRANCH_RETURN && !speculative.ras.empty())
    speculative.ras.pop_back();
}

const cache_entry* model::lookup_cache(uint64_t pc)
{
  if (!config.jcache)
    return nullptr;
  if (config.jcache_unbounded) {
    auto it = unbounded_cache.find(pc);
    if (it == unbounded_cache.end())
      return nullptr;
    it->second.stamp = ++stamp;
    return &it->second;
  }
  auto& set = cache[(pc >> 2) % cache.size()];
  auto it = std::find_if(set.begin(), set.end(), [pc](const auto& item) { return item.start == pc; });
  if (it == set.end())
    return nullptr;
  it->stamp = ++stamp;
  return &*it;
}

const model::path_records* model::lookup_two_cache(uint64_t pc) const
{
  if (!config.two_path || !config.jcache_unbounded)
    return nullptr;
  auto it = two_unbounded_cache.find(pc);
  return it == two_unbounded_cache.end() ? nullptr : &it->second;
}

bool model::same_path(const cache_entry& a, const cache_entry& b, bool include_terminal)
{
  if (a.start != b.start || a.instructions.size() != b.instructions.size())
    return false;
  for (std::size_t i = 0; i < a.instructions.size(); ++i) {
    const auto& lhs = a.instructions[i];
    const auto& rhs = b.instructions[i];
    if (lhs.pc != rhs.pc || lhs.branch != rhs.branch)
      return false;
    if (include_terminal || i + 1 != a.instructions.size()) {
      if (lhs.taken != rhs.taken || (lhs.taken && lhs.target != rhs.target))
        return false;
    }
  }
  return true;
}

std::optional<ftq_entry> model::predict(unsigned width, uint64_t cycle, const std::deque<ooo_model_instr>* direction_oracle)
{
  if (!pc_valid || blocked_instruction || cycle < override_resume)
    return std::nullopt;
  ftq_entry entry;
  entry.sequence = ++sequence;
  entry.start = prediction_pc;
  entry.before = speculative;
  entry.ready_cycle = cycle + config.prediction_latency;
  // The ordinary BTB and Jcache are probed from the same fetch PC.  The BTB
  // result is consumed by the miss path (and by the terminal prediction on a
  // cache hit), while a cache hit supplies the stored path directly.
  bool btb_l0_hit = false;
  (void)lookup_btb(prediction_pc, btb_l0_hit);
  if (config.jcache)
    ++stats.jcache_lookups;
  const auto* hit = lookup_cache(prediction_pc);
  bool cache_prefix_matches = hit && hit->instructions.size() <= width;
  const auto* two_candidates = lookup_two_cache(prediction_pc);
  if (config.two_path) {
    ++stats.two_path_lookups;
    if (two_candidates)
      stats.two_path_candidates += two_candidates->size();
  }
  // The queued descriptors correspond to the prefix already predicted but
  // not yet consumed by the IFU.  This is the trace position at which a new
  // candidate must be validated.
  const std::size_t cache_oracle_offset = direction_oracle ? oracle_pending : 0;
  std::optional<uint64_t> cache_oracle_next;
  if (cache_prefix_matches && config.perfect_direction && direction_oracle) {
    if (cache_oracle_offset + hit->instructions.size() > direction_oracle->size()) {
      cache_prefix_matches = false;
      ++stats.jcache_oracle_short;
    } else {
      for (std::size_t i = 0; i < hit->instructions.size(); ++i) {
        const auto& actual = direction_oracle->at(cache_oracle_offset + i);
        const auto& stored = hit->instructions[i];
        if (actual.ip.to<uint64_t>() != stored.pc) {
          ++stats.jcache_pc_mismatches;
          cache_prefix_matches = false;
          break;
        }
        const bool internal = i + 1 != hit->instructions.size();
        if (internal && (stored.branch == BRANCH_CONDITIONAL || stored.branch == BRANCH_OTHER) && actual.branch_taken != stored.taken) {
          ++stats.jcache_direction_mismatches;
          cache_prefix_matches = false;
          break;
        }
      if (!internal && actual.is_branch && actual.branch_taken
          && (actual.branch == BRANCH_CONDITIONAL || actual.branch == BRANCH_OTHER)
          && actual.branch_target.to<uint64_t>() != stored.target) {
          ++stats.jcache_terminal_validation_misses;
          cache_prefix_matches = false;
          break;
        }
      }
    }
    if (!cache_prefix_matches)
      ++stats.jcache_path_mismatches;
    const auto next_oracle = cache_oracle_offset + hit->instructions.size();
    if (cache_prefix_matches && next_oracle < direction_oracle->size()) {
      cache_oracle_next = direction_oracle->at(next_oracle).ip.to<uint64_t>();
      if (*cache_oracle_next != hit->next)
        ++stats.jcache_next_mismatches;
    }
  }

  // Ideal two-path lookup.  The trainer keeps the two most frequent complete
  // candidates for each start PC.  A candidate is accepted only after its
  // PCs, branch outcomes, taken targets, and next PC match the committed
  // trace prefix.  The trace is therefore used for validation, never as an
  // injected prediction.
  if (config.two_path && direction_oracle && two_candidates && !two_candidates->empty()) {
    const cache_entry* selected = nullptr;
    std::size_t selected_rank = 0;
    for (std::size_t rank = 0; rank < two_candidates->size(); ++rank) {
      const auto& candidate = two_candidates->at(rank).trace;
      if (candidate.instructions.empty() || candidate.instructions.size() > width
          || cache_oracle_offset + candidate.instructions.size() > direction_oracle->size())
        continue;
      bool matches = true;
      for (std::size_t i = 0; i < candidate.instructions.size(); ++i) {
        const auto& actual = direction_oracle->at(cache_oracle_offset + i);
        const auto& stored = candidate.instructions[i];
        const bool internal = i + 1 != candidate.instructions.size();
        if (actual.ip.to<uint64_t>() != stored.pc || actual.is_branch != (stored.branch != NOT_BRANCH)
            || (actual.is_branch && actual.branch != stored.branch)
            || (internal && actual.is_branch && actual.branch_taken != stored.taken)
            || (internal && actual.is_branch && actual.branch_taken
                && actual.branch_target.to<uint64_t>() != stored.target)) {
          matches = false;
          break;
        }
      }
      if (matches) {
        selected = &candidate;
        selected_rank = rank;
        break;
      }
    }
    if (selected) {
      entry.cached = true;
      entry.two_path = true;
      entry.ready_cycle = cycle;
      entry.jcache_start = selected->start;
      ++stats.two_path_hits;
      if (selected_rank == 0)
        ++stats.two_path_primary_hits;
      else
        ++stats.two_path_alternate_hits;
      ++stats.jcache_hits;
      stats.two_path_instructions += selected->instructions.size();
      auto descriptors = selected->instructions;
      std::size_t oracle_offset = cache_oracle_offset;
      for (std::size_t i = 0; i < descriptors.size(); ++i) {
        const auto& stored = descriptors[i];
        const bool internal = i + 1 != descriptors.size();
        std::optional<bool> direction_override;
        std::optional<branch_type> branch_override;
        if (direction_oracle && oracle_offset < direction_oracle->size()
            && direction_oracle->at(oracle_offset).ip.to<uint64_t>() == stored.pc) {
          const auto& actual = direction_oracle->at(oracle_offset);
          if (actual.is_branch && (actual.branch == BRANCH_CONDITIONAL || actual.branch == BRANCH_OTHER))
            direction_override = actual.branch_taken;
          if (actual.is_branch)
            branch_override = actual.branch;
          ++oracle_offset;
        }
        // Internal edges come from the selected path. The terminal branch is
        // still supplied by the ordinary BTB/direction machinery, as in the
        // single-path Jcache; 2-path changes which stable prefix is available.
        const auto* stored_descriptor = internal ? &stored : nullptr;
        auto value = predict_one(stored.pc, internal, stored_descriptor, direction_override, branch_override);
        value.internal = i + 1 != descriptors.size();
        entry.instructions.push_back(value);
      }
      entry.next = selected->next;
      if (direction_oracle && cache_oracle_offset + descriptors.size() < direction_oracle->size())
        entry.next = direction_oracle->at(cache_oracle_offset + descriptors.size()).ip.to<uint64_t>();
      prediction_pc = entry.next;
      entry.after = speculative;
      ++stats.predicted_blocks;
      return entry;
    }
    ++stats.two_path_misses;
  }
  if (cache_prefix_matches) {
    entry.cached = true;
    entry.ready_cycle = cycle;
    entry.jcache_start = hit->start;
    ++stats.jcache_hits;
    auto descriptors = hit->instructions; // No lookup pointer survives replacement.
    std::size_t oracle_offset = cache_oracle_offset;
    for (std::size_t i = 0; i < descriptors.size(); ++i) {
      bool internal = i + 1 != descriptors.size();
      std::optional<bool> cached_direction;
      std::optional<branch_type> cached_branch;
      if (config.perfect_direction && direction_oracle && oracle_offset < direction_oracle->size()
          && direction_oracle->at(oracle_offset).ip.to<uint64_t>() == descriptors[i].pc) {
        const auto& actual = direction_oracle->at(oracle_offset);
        if (actual.is_branch && (actual.branch == BRANCH_CONDITIONAL || actual.branch == BRANCH_OTHER))
          cached_direction = actual.branch_taken;
        if (actual.is_branch)
          cached_branch = actual.branch;
        ++oracle_offset;
      }
      // Internal entries are supplied by the cached path.  The terminal
      // branch keeps the normal BTB/indirect/RAS target prediction; the cache
      // stores the path up to that branch, not a replacement target predictor.
      const auto* stored_descriptor = internal ? &descriptors[i] : nullptr;
      if (!cached_branch)
        cached_branch = descriptors[i].branch;
      auto value = predict_one(descriptors[i].pc, internal, stored_descriptor, cached_direction, cached_branch);
      entry.instructions.push_back(value);
    }
    const auto& last = entry.instructions.back();
    auto late_next = last.taken ? last.target : last.fallthrough;
    // Trace input contains only committed-path records. Keep tNFP mismatch
    // telemetry, but use the committed next PC to preserve trace alignment.
    entry.next = cache_oracle_next.value_or(hit->next);
    // In the trace-driven perfect-direction mode, the committed stream is the
    // only legal downstream input.  A terminal target miss is recorded and the
    // branch will redirect when it resolves; installing a speculative override
    // here would send the trace reader down an unavailable wrong-path stream.
    if (!(config.perfect_direction && direction_oracle) && late_next != entry.next) {
      entry.override_cycle = cycle + config.prediction_latency;
      entry.override_next = late_next;
    }
  } else {
    // A miss still needs an FTQ slot. A hit is intentionally allowed while
    // the ordinary FTQ is full because it enters the separate Jcache stream.
    if (ftq.size() >= config.ftq_size) {
      ++stats.ftq_full;
      speculative = entry.before;
      return std::nullopt;
    }
    uint64_t pc = prediction_pc;
    auto first_line = pc >> 6;
    const bool oracle_mode = config.perfect_direction && direction_oracle;
    std::size_t oracle_offset = 0;
    if (oracle_mode) {
      auto ordinary = ftq.begin();
      auto cached = jcache_stream.begin();
      while (ordinary != ftq.end() || cached != jcache_stream.end()) {
        const bool take_cached = ordinary == ftq.end() || (cached != jcache_stream.end() && cached->sequence < ordinary->sequence);
        const auto& queued = take_cached ? *cached++ : *ordinary++;
        oracle_offset += queued.instructions.size() - queued.cursor;
      }
      oracle_offset = oracle_pending;
    }
    for (unsigned i = 0; i < width; ++i) {
      const ooo_model_instr* actual = nullptr;
      if (oracle_mode) {
        if (oracle_offset >= direction_oracle->size())
          break;
        actual = &direction_oracle->at(oracle_offset);
        pc = actual->ip.to<uint64_t>();
      } else if (code.find(pc) == code.end()) {
        break; // Unknown wrong-path code is not fetched from the trace.
      }
      std::optional<bool> direction_override;
      std::optional<branch_type> branch_override;
      if (actual) {
        if (actual->is_branch && (actual->branch == BRANCH_CONDITIONAL || actual->branch == BRANCH_OTHER)) {
          direction_override = actual->branch_taken;
          branch_override = actual->branch;
        }
        ++oracle_offset;
      }
      auto value = predict_one(pc, false, nullptr, direction_override, branch_override);
      entry.instructions.push_back(value);
      if (value.btb_hit && !value.l0_hit)
        entry.ready_cycle = std::max(entry.ready_cycle, cycle + config.btb_latency);
      if (actual) {
        // The trace is the committed stream. Follow its next PC while keeping
        // the predictor's target in the descriptor so a target miss is still
        // detected when the branch is supplied.
        if (oracle_offset < direction_oracle->size())
          pc = direction_oracle->at(oracle_offset).ip.to<uint64_t>();
        else
          pc = actual->branch_taken ? actual->branch_target.to<uint64_t>() : value.fallthrough;
        if (actual->branch_taken || (pc >> 6) != first_line || instruction(actual->ip.to<uint64_t>()).repeat)
          break;
      } else {
        pc = value.taken ? value.target : value.fallthrough;
        if (value.taken || (pc >> 6) != first_line)
          break;
      }
    }
    entry.next = pc;
  }
  if (entry.instructions.empty()) {
    speculative = entry.before;
    return std::nullopt;
  }
  prediction_pc = entry.next;
  entry.after = speculative;
  ++stats.predicted_blocks;
  return entry;
}

void model::record_prediction(const ftq_entry& entry)
{
  oracle_pending += entry.instructions.size();
  if (entry.cached)
    jcache_stream.push_back(entry);
  else
    ftq.push_back(entry);
}

void model::oracle_consumed()
{
  if (oracle_pending)
    --oracle_pending;
}

void model::oracle_skipped()
{
  if (oracle_pending)
    --oracle_pending;
}

void model::recompute_oracle_pending()
{
  oracle_pending = 0;
  auto add = [&](const auto& queue) {
    for (const auto& entry : queue)
      oracle_pending += entry.instructions.size() - entry.cursor;
  };
  add(ftq);
  add(jcache_stream);
}

void model::apply_overrides(uint64_t cycle)
{
  if (blocked_instruction)
    return;
  ftq_entry* selected = nullptr;
  for (auto& entry : ftq) {
    if (entry.override_cycle && entry.override_cycle <= cycle && (!selected || entry.sequence < selected->sequence))
      selected = &entry;
  }
  for (auto& entry : jcache_stream) {
    if (entry.override_cycle && entry.override_cycle <= cycle && (!selected || entry.sequence < selected->sequence))
      selected = &entry;
  }
  if (!selected)
    return;

  const auto selected_sequence = selected->sequence;
  const bool selected_in_ftq = std::any_of(ftq.begin(), ftq.end(), [selected](const auto& entry) { return &entry == selected; });
  auto discard_younger = [&](auto& queue, bool contains_selected) {
    bool passed_selected = false;
    auto first = std::remove_if(queue.begin(), queue.end(), [&](const auto& entry) {
      const bool is_selected = &entry == selected;
      const bool younger = entry.sequence > selected_sequence || (contains_selected && passed_selected && entry.sequence == selected_sequence);
      if (is_selected)
        passed_selected = true;
      if (younger) {
        ++stats.flushed_ftq;
        return true;
      }
      return false;
    });
    queue.erase(first, queue.end());
  };
  discard_younger(ftq, selected_in_ftq);
  discard_younger(jcache_stream, !selected_in_ftq);
  speculative = selected->after;
  prediction_pc = selected->override_next;
  selected->next = selected->override_next;
  selected->override_cycle = 0;
  ++stats.predictor_overrides;
  ++stats.override_bubbles;
  override_resume = cycle + 1;
  recompute_oracle_pending();
}

void model::resolve(const ooo_model_instr& instr)
{
  if (!instr.is_branch || instr.frontend_resolved)
    return;
  if (instr.jcache_internal && instr.branch_mispredicted) {
    invalidate(instr.frontend_jcache_start);
    auto pc = instr.ip.to<uint64_t>();
    bias[(pc >> 2) % bias.size()] = {pc, 0, instr.branch_taken, true};
  }
  if (!instr.jcache_internal && (instr.branch == BRANCH_CONDITIONAL || instr.branch == BRANCH_OTHER)) {
    auto& value = direction[instr.frontend_direction_index];
    value = instr.branch_taken ? std::min<uint8_t>(3, static_cast<uint8_t>(value + 1)) : (value ? static_cast<uint8_t>(value - 1) : 0);
  }
  update_btb(l0, config.l0_entries, instr);
  update_btb(l1, config.l1_entries, instr);
  update_indirect(instr);
}

void model::redirect(const ooo_model_instr& instr, uint64_t cycle)
{
  stats.flushed_ftq += ftq.size() + jcache_stream.size();
  ftq.clear();
  jcache_stream.clear();
  oracle_pending = 0;
  speculative.history = instr.frontend_history_before;
  speculative.ras = instr.frontend_ras_before;
  descriptor actual;
  actual.pc = instr.ip.to<uint64_t>();
  actual.branch = instr.branch;
  actual.taken = instr.branch_taken;
  actual.fallthrough = actual.pc + instruction(actual.pc).size;
  advance_context(actual);
  prediction_pc = instr.branch_taken ? instr.branch_target.to<uint64_t>() : actual.fallthrough;
  pc_valid = true;
  blocked_instruction.reset();
  override_resume = cycle;
  stats.recovery_latency += cycle - blocked_since;
}

void model::resync(uint64_t pc)
{
  ftq.clear();
  jcache_stream.clear();
  speculative = {};
  prediction_pc = pc;
  pc_valid = true;
  blocked_instruction.reset();
  override_resume = 0;
  oracle_pending = 0;
  ++stats.frontend_resyncs;
}

bool model::stable(uint64_t pc, bool taken) const
{
  const auto& item = bias[(pc >> 2) % bias.size()];
  return item.valid && item.pc == pc && item.direction == taken && item.count >= config.stable_threshold;
}

void model::train_candidate(cache_entry trace)
{
  // The terminal branch's outgoing edge is not an internal stitched edge.
  // A cached ordinary block with only a terminal taken saves no taken boundary.
  if (trace.instructions.size() < 2
      || std::none_of(trace.instructions.begin(), std::prev(trace.instructions.end()), [](const auto& d) { return d.taken; }))
    return;
  auto same = [&trace](const auto& value) { return same_path(value, trace, false); };
  auto it = std::find_if(training.begin(), training.end(), [&trace](const auto& value) { return value.trace.start == trace.start; });
  if (it == training.end()) {
    if (training.size() == config.training_entries)
      it = std::min_element(training.begin(), training.end(), [](const auto& a, const auto& b) { return a.stamp < b.stamp; });
    else {
      training.emplace_back();
      it = std::prev(training.end());
    }
    *it = {trace, 1, ++stamp};
  } else {
    it->count = same(it->trace) ? it->count + 1 : 1;
    it->trace = trace;
    it->stamp = ++stamp;
  }
  if (it->count < config.training_threshold)
    return;
  if (config.jcache_unbounded) {
    trace.stamp = ++stamp;
    auto hit = unbounded_cache.find(trace.start);
    if (hit != unbounded_cache.end()) {
      if (same(hit->second)) {
        trace.useful = std::min(3u, hit->second.useful + 1);
        hit->second = std::move(trace);
      }
      else {
        hit->second = std::move(trace);
      }
    } else {
      unbounded_cache.emplace(trace.start, std::move(trace));
      ++stats.jcache_insertions;
    }
    return;
  }
  auto& set = cache[(trace.start >> 2) % cache.size()];
  auto hit = std::find_if(set.begin(), set.end(), [&trace](const auto& value) { return value.start == trace.start; });
  trace.stamp = ++stamp;
  if (hit != set.end()) {
    if (same(*hit))
      trace.useful = std::min(3u, hit->useful + 1);
    *hit = std::move(trace);
  } else if (set.size() < config.jcache_ways) {
    set.push_back(std::move(trace));
    ++stats.jcache_insertions;
  } else {
    auto victim = std::min_element(set.begin(), set.end(), [](const auto& a, const auto& b) {
      return a.useful == b.useful ? a.stamp < b.stamp : a.useful < b.useful;
    });
    *victim = std::move(trace);
    ++stats.jcache_insertions;
    ++stats.jcache_evictions;
  }
}

void model::train_two_candidate(const cache_entry& trace)
{
  if (!config.two_path || !config.jcache_unbounded || trace.instructions.size() < 2
      || std::none_of(trace.instructions.begin(), std::prev(trace.instructions.end()), [](const auto& d) { return d.taken; }))
    return;

  auto& records = two_training[trace.start];
  auto it = std::find_if(records.begin(), records.end(), [&trace](const auto& value) {
    // Terminal direction/target is deliberately excluded from path identity.
    // It is predicted by the ordinary BPU on a hit; splitting on it would
    // waste the second slot on two copies of the same internal path.
    return same_path(value.trace, trace, false);
  });
  if (it == records.end()) {
    records.push_back({trace, 1, ++stamp});
    it = std::prev(records.end());
  } else {
    it->count++;
    it->trace = trace;
    it->stamp = ++stamp;
  }
  if (it->count < config.training_threshold)
    return;

  std::vector<std::size_t> order(records.size());
  std::iota(order.begin(), order.end(), 0);
  std::sort(order.begin(), order.end(), [&records](std::size_t a, std::size_t b) {
    return records[a].count > records[b].count
           || (records[a].count == records[b].count && records[a].stamp > records[b].stamp);
  });
  auto& selected = two_unbounded_cache[trace.start];
  selected.clear();
  for (const auto index : order) {
    if (records[index].count < config.training_threshold)
      continue;
    auto value = records[index];
    value.trace.useful = std::min(3u, value.count);
    selected.push_back(std::move(value));
    if (selected.size() == 2)
      break;
  }
}

void model::finish_candidate(uint64_t next)
{
  if (building) {
    building->next = next;
    auto trace = std::move(*building);
    train_two_candidate(trace);
    train_candidate(std::move(trace));
    building.reset();
  }
}

void model::retire(const ooo_model_instr& instr)
{
  if (!config.jcache)
    return;
  auto pc = instr.ip.to<uint64_t>();
  if (instruction(pc).repeat) {
    // REP has variable dynamic length; never store it as a fixed cached path.
    finish_candidate(pc);
    return;
  }
  auto next = instr.branch_taken ? instr.branch_target.to<uint64_t>() : pc + instruction(pc).size;
  // Stability is queried before this observation updates the table.
  bool direct = instr.branch == BRANCH_DIRECT_JUMP || instr.branch == BRANCH_DIRECT_CALL;
  bool can_cross = direct || (instr.branch == BRANCH_CONDITIONAL && stable(pc, instr.branch_taken));
  if (!building && instr.frontend_block_start) {
    building.emplace();
    building->start = pc;
  }
  if (building) {
    descriptor value;
    value.pc = pc;
    value.branch = instr.branch;
    value.taken = instr.branch_taken;
    value.target = instr.branch_target.to<uint64_t>();
    value.fallthrough = pc + instruction(pc).size;
    building->instructions.push_back(value);
    auto taken_count = std::count_if(building->instructions.begin(), building->instructions.end(), [](const auto& d) { return d.taken; });
    if ((instr.is_branch && !can_cross) || building->instructions.size() >= config.max_instructions || taken_count >= config.max_taken)
      finish_candidate(next);
  }
  if (instr.is_branch) {
    auto& item = bias[(pc >> 2) % bias.size()];
    if (!item.valid || item.pc != pc)
      item = {pc, 1, instr.branch_taken, true};
    else if (item.direction == instr.branch_taken)
      item.count = std::min(15u, item.count + 1);
    else {
      item.direction = instr.branch_taken;
      item.count = 0;
    }
  }
}

void model::invalidate(uint64_t start)
{
  two_unbounded_cache.erase(start);
  two_training.erase(start);
  if (config.jcache_unbounded) {
    unbounded_cache.erase(start);
    training.erase(std::remove_if(training.begin(), training.end(), [start](const auto& value) { return value.trace.start == start; }), training.end());
    return;
  }
  auto& set = cache[(start >> 2) % cache.size()];
  set.erase(std::remove_if(set.begin(), set.end(), [start](const auto& value) { return value.start == start; }), set.end());
  training.erase(std::remove_if(training.begin(), training.end(), [start](const auto& value) { return value.trace.start == start; }), training.end());
}

std::size_t model::cache_size() const
{
  if (config.jcache_unbounded)
    return unbounded_cache.size();
  std::size_t result = 0;
  for (const auto& set : cache)
    result += set.size();
  return result;
}

std::size_t model::two_path_cache_size() const
{
  std::size_t result = 0;
  for (const auto& [start, entries] : two_unbounded_cache)
    result += entries.size();
  return result;
}

void model::reset_stats(unsigned width)
{
  stats = {};
  stats.jcache_unbounded = config.jcache_unbounded;
  stats.perfect_direction = config.perfect_direction;
  stats.ideal_backend = config.ideal_backend;
  stats.rename_histogram.resize(width + 1);
}
} // namespace champsim::frontend
