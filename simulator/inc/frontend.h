/* SPDX-License-Identifier: Apache-2.0 */
#ifndef CHAMPSIM_DECOUPLED_FRONTEND_H
#define CHAMPSIM_DECOUPLED_FRONTEND_H

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "instruction.h"

namespace champsim::frontend
{
struct configuration {
  bool enabled = false;
  bool jcache = false;
  bool jcache_unbounded = false;
  // Research upper bound: keep two independently trained paths per start PC.
  // The current implementation is intentionally unbounded and is only valid
  // with --jcache-unbounded; finite-capacity replacement is a later study.
  bool two_path = false;
  bool perfect = false;
  bool perfect_direction = false;
  bool perfect_icache = false;
  // Diagnostic upper bound: complete data loads/stores without cache or DRAM
  // latency, while retaining register dependencies and instruction ordering.
  bool ideal_backend = false;
  bool fdip = true;
  unsigned blocks_per_cycle = 1;
  unsigned ftq_size = 24;
  unsigned prediction_latency = 3;
  unsigned btb_latency = 3;
  unsigned l0_entries = 256;
  unsigned l1_entries = 8192;
  unsigned indirect_entries = 4096;
  unsigned indirect_ways = 4;
  unsigned indirect_targets = 4;
  unsigned ras_size = 32;
  unsigned jcache_entries = 2048;
  unsigned jcache_ways = 4;
  unsigned stable_entries = 4096;
  unsigned stable_threshold = 15;
  unsigned training_entries = 64;
  unsigned training_threshold = 2;
  unsigned max_instructions = 16;
  unsigned max_taken = 5;
  bool upstream_prediction_disabled = false;
};

struct static_instruction {
  uint64_t pc = 0;
  unsigned size = 1;
  branch_type branch = NOT_BRANCH;
  bool repeat = false;
};

// Actual direction/target never enters a prediction descriptor.
struct descriptor {
  uint64_t pc = 0;
  uint64_t target = 0;
  uint64_t fallthrough = 0;
  uint64_t history_before = 0;
  uint32_t direction_index = 0;
  branch_type branch = NOT_BRANCH;
  bool taken = false;
  bool internal = false;
  bool btb_hit = false;
  bool l0_hit = false;
  bool ras_used = false;
  bool ras_hit = false;
  std::vector<uint64_t> ras_before;
};

struct context {
  uint64_t history = 0;
  std::vector<uint64_t> ras;
};

struct ftq_entry {
  uint64_t sequence = 0;
  uint64_t start = 0;
  uint64_t next = 0;
  uint64_t ready_cycle = 0;
  uint64_t override_cycle = 0;
  uint64_t override_next = 0;
  uint64_t jcache_start = 0;
  bool cached = false;
  bool two_path = false;
  bool repeat_active = false;
  std::size_t cursor = 0;
  context before;
  context after;
  std::vector<descriptor> instructions;
};

struct cache_entry {
  uint64_t start = 0;
  uint64_t next = 0;
  uint64_t stamp = 0;
  unsigned useful = 0;
  std::vector<descriptor> instructions;
};

struct counters {
  uint64_t cycles = 0, predicted_blocks = 0, fetched_instructions = 0;
  uint64_t basic_blocks = 0, basic_block_instructions = 0;
  uint64_t renamed_instructions = 0, dispatched_instructions = 0;
  uint64_t decoded_instructions = 0;
  uint64_t ftq_full = 0, prediction_wait = 0, input_wait = 0;
  uint64_t recovery_cycles = 0, icache_wait = 0, buffer_full = 0;
  uint64_t blocks_limited = 0, prefetches = 0;
  uint64_t branch_predictions = 0, conditional_predictions = 0;
  uint64_t direction_misses = 0, target_misses = 0, btb_misses = 0;
  uint64_t undiscovered_branches = 0;
  uint64_t ras_predictions = 0, ras_hits = 0, ras_misses = 0;
  uint64_t jcache_target_misses = 0, jcache_internal_target_misses = 0, jcache_terminal_target_misses = 0;
  uint64_t jcache_terminal_validation_misses = 0;
  uint64_t frontend_resyncs = 0;
  std::array<uint64_t, 8> branch_predictions_by_type{};
  std::array<uint64_t, 8> direction_misses_by_type{};
  std::array<uint64_t, 8> target_misses_by_type{};
  std::array<uint64_t, 8> btb_misses_by_type{};
  std::array<uint64_t, 8> undiscovered_by_type{};
  uint64_t decode_redirects = 0, execute_redirects = 0;
  uint64_t recovery_latency = 0, flushed_ftq = 0;
  uint64_t jcache_lookups = 0, jcache_hits = 0, jcache_instructions = 0;
  uint64_t jcache_insertions = 0, jcache_evictions = 0, jcache_internal_exits = 0;
  uint64_t jcache_path_mismatches = 0;
  uint64_t two_path_lookups = 0, two_path_candidates = 0;
  uint64_t two_path_hits = 0, two_path_primary_hits = 0, two_path_alternate_hits = 0;
  uint64_t two_path_misses = 0, two_path_instructions = 0;
  uint64_t jcache_pc_mismatches = 0, jcache_direction_mismatches = 0;
  uint64_t jcache_next_mismatches = 0, jcache_oracle_short = 0;
  uint64_t repeat_iterations = 0;
  uint64_t predictor_overrides = 0, override_bubbles = 0;
  // Mutually exclusive cycle classification.  These are simulator heuristics
  // used to identify the dominant source of lost throughput; the detailed
  // counters above intentionally retain overlapping stall causes.
  uint64_t frontend_bound_cycles = 0, backend_bound_cycles = 0;
  uint64_t bad_speculation_cycles = 0, retiring_cycles = 0, idle_cycles = 0;
  uint64_t frontend_prediction_stall_cycles = 0, frontend_recovery_stall_cycles = 0;
  uint64_t frontend_icache_stall_cycles = 0, frontend_ftq_stall_cycles = 0;
  uint64_t frontend_block_limit_stall_cycles = 0, frontend_buffer_stall_cycles = 0;
  uint64_t frontend_no_source_cycles = 0, frontend_source_not_ready_cycles = 0;
  uint64_t frontend_source_ready_cycles = 0, frontend_supply_zero_cycles = 0;
  uint64_t frontend_supply_limited_cycles = 0, frontend_queue_backpressure_cycles = 0;
  uint64_t backend_backpressure_cycles = 0, backend_rename_zero_cycles = 0;
  uint64_t rob_head_wait_cycles = 0, rob_head_unscheduled_cycles = 0;
  uint64_t rob_head_execution_wait_cycles = 0, rob_head_memory_wait_cycles = 0;
  uint64_t rob_head_completion_bandwidth_cycles = 0, rename_register_wait_cycles = 0;
  uint64_t backend_rob_full_cycles = 0, backend_scheduler_stall_cycles = 0;
  uint64_t backend_lsq_stall_cycles = 0, backend_dispatch_stall_cycles = 0;
  // Per-queue diagnostics. These counters identify which downstream queue
  // prevents a ready instruction from advancing; they intentionally retain
  // overlap with the mutually-exclusive cycle classification above.
  uint64_t ifetch_buffer_full_cycles = 0, dib_hit_buffer_full_cycles = 0;
  uint64_t decode_buffer_full_cycles = 0, dispatch_buffer_full_cycles = 0;
  uint64_t ifetch_supply_block_cycles = 0;
  uint64_t promote_dib_capacity_stall_cycles = 0, promote_decode_capacity_stall_cycles = 0;
  uint64_t decode_dispatch_capacity_stall_cycles = 0;
  uint64_t dispatch_block_ready_cycles = 0, dispatch_block_rob_cycles = 0;
  uint64_t dispatch_block_lq_cycles = 0, dispatch_block_sq_cycles = 0;
  uint64_t dispatch_nonempty_cycles = 0;
  uint64_t ifetch_occupancy_sum = 0, dib_hit_occupancy_sum = 0;
  uint64_t decode_occupancy_sum = 0, dispatch_occupancy_sum = 0;
  uint64_t ftq_occupancy_sum = 0, jcache_stream_occupancy_sum = 0, rob_occupancy_sum = 0;
  std::size_t max_ifetch_occupancy = 0, max_dib_hit_occupancy = 0;
  std::size_t max_decode_occupancy = 0, max_dispatch_occupancy = 0;
  std::size_t max_ftq_occupancy = 0, max_jcache_stream_occupancy = 0, max_rob_occupancy = 0;
  bool jcache_unbounded = false, perfect_direction = false, ideal_backend = false;
  std::vector<uint64_t> rename_histogram;
};

class model
{
  struct btb_entry {
    uint64_t pc = 0, target = 0, stamp = 0;
    branch_type branch = NOT_BRANCH;
    bool valid = false;
  };
  struct indirect_entry {
    uint64_t pc = 0, history_tag = 0, target = 0, stamp = 0;
    bool valid = false;
  };
  struct bias_entry {
    uint64_t pc = 0;
    unsigned count = 0;
    bool direction = false, valid = false;
  };
  struct training_entry {
    cache_entry trace;
    unsigned count = 0;
    uint64_t stamp = 0;
  };
  // Unlike the ordinary Jcache trainer, the upper-bound 2-path trainer keeps
  // every observed candidate for a start PC. This lets the two most frequent
  // paths be selected without imposing a hidden dictionary capacity.
  using path_records = std::vector<training_entry>;
  std::vector<btb_entry> l0, l1;
  std::vector<indirect_entry> indirect;
  std::array<uint8_t, 16384> direction{};
  std::vector<bias_entry> bias;
  std::vector<std::vector<cache_entry>> cache;
  std::unordered_map<uint64_t, cache_entry> unbounded_cache;
  std::unordered_map<uint64_t, path_records> two_training;
  std::unordered_map<uint64_t, path_records> two_unbounded_cache;
  std::vector<training_entry> training;
  std::optional<cache_entry> building;
  std::unordered_map<uint64_t, static_instruction> code;
  uint64_t stamp = 0, sequence = 0;
  uint64_t override_resume = 0;
  std::optional<btb_entry> lookup_btb(uint64_t pc, bool& l0_hit);
  std::optional<uint64_t> lookup_indirect(uint64_t pc, uint64_t history) const;
  void update_btb(std::vector<btb_entry>& table, unsigned capacity, const ooo_model_instr& instr);
  void update_indirect(const ooo_model_instr& instr);
  descriptor predict_one(uint64_t pc, bool internal = false, const descriptor* stored = nullptr,
                         std::optional<bool> direction_override = std::nullopt,
                         std::optional<branch_type> branch_override = std::nullopt);
  void advance_context(const descriptor& prediction);
  void train_candidate(cache_entry trace);
  void train_two_candidate(const cache_entry& trace);
  void finish_candidate(uint64_t next);
  [[nodiscard]] static bool same_path(const cache_entry& a, const cache_entry& b, bool include_terminal);
  [[nodiscard]] const path_records* lookup_two_cache(uint64_t pc) const;

public:
  configuration config;
  counters stats;
  context speculative;
  std::deque<ftq_entry> ftq;
  // Jcache hits are kept in a separate stream. They preserve prediction order
  // with FTQ entries but never consume an FTQ slot or issue an I-cache fetch.
  std::deque<ftq_entry> jcache_stream;
  std::size_t oracle_pending = 0;
  uint64_t prediction_pc = 0;
  bool pc_valid = false;
  std::optional<uint64_t> blocked_instruction;
  uint64_t blocked_since = 0;

  model();
  void configure(configuration value);
  void load_code(const std::string& filename);
  void add_code(static_instruction value);
  [[nodiscard]] static_instruction instruction(uint64_t pc) const;
  [[nodiscard]] std::optional<ftq_entry> predict(unsigned width, uint64_t cycle,
                                                  const std::deque<ooo_model_instr>* direction_oracle = nullptr);
  void record_prediction(const ftq_entry& entry);
  void oracle_consumed();
  void oracle_skipped();
  void recompute_oracle_pending();
  void apply_overrides(uint64_t cycle);
  void resolve(const ooo_model_instr& instr);
  void retire(const ooo_model_instr& instr);
  void redirect(const ooo_model_instr& instr, uint64_t cycle);
  void resync(uint64_t pc);
  void invalidate(uint64_t start);
  [[nodiscard]] const cache_entry* lookup_cache(uint64_t pc);
  [[nodiscard]] bool stable(uint64_t pc, bool taken) const;
  [[nodiscard]] std::size_t cache_size() const;
  [[nodiscard]] std::size_t two_path_cache_size() const;
  void reset_stats(unsigned width);
};
} // namespace champsim::frontend
#endif
