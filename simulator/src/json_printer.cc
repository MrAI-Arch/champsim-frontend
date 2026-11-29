/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <algorithm>
#include <utility>
#include <nlohmann/json.hpp>

#include "stats_printer.h"

void to_json(nlohmann::json& j, const O3_CPU::stats_type& stats)
{
  constexpr std::array types{branch_type::BRANCH_DIRECT_JUMP, branch_type::BRANCH_INDIRECT,      branch_type::BRANCH_CONDITIONAL,
                             branch_type::BRANCH_DIRECT_CALL, branch_type::BRANCH_INDIRECT_CALL, branch_type::BRANCH_RETURN};

  auto total_mispredictions = std::ceil(
      std::accumulate(std::begin(types), std::end(types), 0LL, [btm = stats.branch_type_misses](auto acc, auto next) { return acc + btm.value_or(next, 0); }));

  std::map<std::string, std::size_t> mpki{};
  for (auto type : types) {
    mpki.emplace(branch_type_names.at(champsim::to_underlying(type)), stats.branch_type_misses.value_or(type, 0));
  }

  j = nlohmann::json{{"instructions", stats.instrs()},
                     {"cycles", stats.cycles()},
                     {"Avg ROB occupancy at mispredict", std::ceil(stats.total_rob_occupancy_at_branch_mispredict) / std::ceil(total_mispredictions)},
                     {"mispredict", mpki}};
  const auto& fe = stats.frontend;
  j["frontend"] = nlohmann::json{
      {"cycles", fe.cycles}, {"predicted_blocks", fe.predicted_blocks}, {"basic_blocks", fe.basic_blocks},
      {"basic_block_instructions", fe.basic_block_instructions},
      {"basic_block_avg_length", fe.basic_blocks ? static_cast<double>(fe.basic_block_instructions) / fe.basic_blocks : 0.0},
      {"avg_supplied_instructions_per_cycle", fe.cycles ? static_cast<double>(fe.fetched_instructions) / fe.cycles : 0.0},
      {"frontend_supplied_instructions_per_cycle", fe.cycles ? static_cast<double>(fe.fetched_instructions) / fe.cycles : 0.0},
      {"fetched_instructions", fe.fetched_instructions},
      {"renamed_instructions", fe.renamed_instructions}, {"dispatched_instructions", fe.dispatched_instructions},
      {"decoded_instructions", fe.decoded_instructions},
      {"rename_histogram", fe.rename_histogram}, {"ftq_full_cycles", fe.ftq_full}, {"prediction_wait_cycles", fe.prediction_wait},
      {"input_wait_cycles", fe.input_wait}, {"recovery_cycles", fe.recovery_cycles}, {"icache_wait_cycles", fe.icache_wait},
      {"buffer_full_cycles", fe.buffer_full}, {"block_limit_cycles", fe.blocks_limited}, {"fdip_prefetches", fe.prefetches},
      {"branch_predictions", fe.branch_predictions}, {"conditional_predictions", fe.conditional_predictions},
      {"direction_misses", fe.direction_misses}, {"target_misses", fe.target_misses}, {"btb_misses", fe.btb_misses},
      {"undiscovered_branches", fe.undiscovered_branches}, {"ras_predictions", fe.ras_predictions},
      {"ras_hits", fe.ras_hits}, {"ras_misses", fe.ras_misses},
      {"jcache_target_misses", fe.jcache_target_misses},
      {"jcache_internal_target_misses", fe.jcache_internal_target_misses},
      {"jcache_terminal_target_misses", fe.jcache_terminal_target_misses},
      {"jcache_terminal_validation_misses", fe.jcache_terminal_validation_misses},
      {"frontend_resyncs", fe.frontend_resyncs},
      {"branch_predictions_by_type", fe.branch_predictions_by_type},
      {"direction_misses_by_type", fe.direction_misses_by_type},
      {"target_misses_by_type", fe.target_misses_by_type},
      {"btb_misses_by_type", fe.btb_misses_by_type},
      {"undiscovered_by_type", fe.undiscovered_by_type},
      {"decode_redirects", fe.decode_redirects}, {"execute_redirects", fe.execute_redirects},
      {"recovery_latency_cycles", fe.recovery_latency}, {"flushed_ftq_entries", fe.flushed_ftq},
      {"jcache_lookups", fe.jcache_lookups}, {"jcache_hits", fe.jcache_hits}, {"jcache_instructions", fe.jcache_instructions},
      {"jcache_insertions", fe.jcache_insertions}, {"jcache_evictions", fe.jcache_evictions},
      {"jcache_internal_exits", fe.jcache_internal_exits}, {"jcache_path_mismatches", fe.jcache_path_mismatches},
      {"two_path_lookups", fe.two_path_lookups}, {"two_path_candidates", fe.two_path_candidates},
      {"two_path_hits", fe.two_path_hits}, {"two_path_primary_hits", fe.two_path_primary_hits},
      {"two_path_alternate_hits", fe.two_path_alternate_hits}, {"two_path_misses", fe.two_path_misses},
      {"two_path_instructions", fe.two_path_instructions},
      {"jcache_pc_mismatches", fe.jcache_pc_mismatches}, {"jcache_direction_mismatches", fe.jcache_direction_mismatches},
      {"jcache_next_mismatches", fe.jcache_next_mismatches}, {"jcache_oracle_short", fe.jcache_oracle_short},
      {"repeat_iterations", fe.repeat_iterations}, {"predictor_overrides", fe.predictor_overrides}, {"override_bubbles", fe.override_bubbles},
      {"jcache_unbounded", fe.jcache_unbounded}, {"ideal_backend", fe.ideal_backend},
      {"frontend_bound_cycles", fe.frontend_bound_cycles},
      {"perfect_direction", fe.perfect_direction},
      {"backend_bound_cycles", fe.backend_bound_cycles}, {"bad_speculation_cycles", fe.bad_speculation_cycles},
      {"retiring_cycles", fe.retiring_cycles}, {"idle_cycles", fe.idle_cycles},
      {"frontend_prediction_stall_cycles", fe.frontend_prediction_stall_cycles},
      {"frontend_recovery_stall_cycles", fe.frontend_recovery_stall_cycles},
      {"frontend_icache_stall_cycles", fe.frontend_icache_stall_cycles},
      {"frontend_ftq_stall_cycles", fe.frontend_ftq_stall_cycles},
      {"frontend_block_limit_stall_cycles", fe.frontend_block_limit_stall_cycles},
      {"frontend_buffer_stall_cycles", fe.frontend_buffer_stall_cycles},
      {"frontend_no_source_cycles", fe.frontend_no_source_cycles},
      {"frontend_source_not_ready_cycles", fe.frontend_source_not_ready_cycles},
      {"frontend_source_ready_cycles", fe.frontend_source_ready_cycles},
      {"frontend_supply_zero_cycles", fe.frontend_supply_zero_cycles},
      {"frontend_supply_limited_cycles", fe.frontend_supply_limited_cycles},
      {"frontend_queue_backpressure_cycles", fe.frontend_queue_backpressure_cycles},
      {"backend_backpressure_cycles", fe.backend_backpressure_cycles},
      {"backend_rename_zero_cycles", fe.backend_rename_zero_cycles},
      {"rob_head_wait_cycles", fe.rob_head_wait_cycles},
      {"rob_head_unscheduled_cycles", fe.rob_head_unscheduled_cycles},
      {"rob_head_execution_wait_cycles", fe.rob_head_execution_wait_cycles},
      {"rob_head_memory_wait_cycles", fe.rob_head_memory_wait_cycles},
      {"rob_head_completion_bandwidth_cycles", fe.rob_head_completion_bandwidth_cycles},
      {"rename_register_wait_cycles", fe.rename_register_wait_cycles},
      {"backend_rob_full_cycles", fe.backend_rob_full_cycles},
      {"backend_scheduler_stall_cycles", fe.backend_scheduler_stall_cycles},
      {"backend_lsq_stall_cycles", fe.backend_lsq_stall_cycles},
      {"backend_dispatch_stall_cycles", fe.backend_dispatch_stall_cycles},
      {"ifetch_buffer_full_cycles", fe.ifetch_buffer_full_cycles},
      {"dib_hit_buffer_full_cycles", fe.dib_hit_buffer_full_cycles},
      {"decode_buffer_full_cycles", fe.decode_buffer_full_cycles},
      {"dispatch_buffer_full_cycles", fe.dispatch_buffer_full_cycles},
      {"ifetch_supply_block_cycles", fe.ifetch_supply_block_cycles},
      {"promote_dib_capacity_stall_cycles", fe.promote_dib_capacity_stall_cycles},
      {"promote_decode_capacity_stall_cycles", fe.promote_decode_capacity_stall_cycles},
      {"decode_dispatch_capacity_stall_cycles", fe.decode_dispatch_capacity_stall_cycles},
      {"dispatch_block_ready_cycles", fe.dispatch_block_ready_cycles},
      {"dispatch_block_rob_cycles", fe.dispatch_block_rob_cycles},
      {"dispatch_block_lq_cycles", fe.dispatch_block_lq_cycles},
      {"dispatch_block_sq_cycles", fe.dispatch_block_sq_cycles},
      {"dispatch_nonempty_cycles", fe.dispatch_nonempty_cycles},
      {"ifetch_occupancy_sum", fe.ifetch_occupancy_sum},
      {"dib_hit_occupancy_sum", fe.dib_hit_occupancy_sum},
      {"decode_occupancy_sum", fe.decode_occupancy_sum},
      {"dispatch_occupancy_sum", fe.dispatch_occupancy_sum},
      {"ftq_occupancy_sum", fe.ftq_occupancy_sum},
      {"jcache_stream_occupancy_sum", fe.jcache_stream_occupancy_sum},
      {"rob_occupancy_sum", fe.rob_occupancy_sum},
      {"max_ifetch_occupancy", fe.max_ifetch_occupancy},
      {"max_dib_hit_occupancy", fe.max_dib_hit_occupancy},
      {"max_decode_occupancy", fe.max_decode_occupancy},
      {"max_dispatch_occupancy", fe.max_dispatch_occupancy},
      {"max_ftq_occupancy", fe.max_ftq_occupancy},
      {"max_jcache_stream_occupancy", fe.max_jcache_stream_occupancy},
      {"max_rob_occupancy", fe.max_rob_occupancy}};
}

void to_json(nlohmann::json& j, const CACHE::stats_type& stats)
{
  using hits_value_type = typename decltype(stats.hits)::value_type;
  using misses_value_type = typename decltype(stats.misses)::value_type;
  using miss_merge_value_type = typename decltype(stats.miss_merge)::value_type;
  using fill_value_type = typename decltype(stats.fill)::value_type;

  std::map<std::string, nlohmann::json> statsmap;
  statsmap.emplace("prefetch requested", stats.pf_requested);
  statsmap.emplace("prefetch issued", stats.pf_issued);
  statsmap.emplace("useful prefetch", stats.pf_useful);
  statsmap.emplace("useless prefetch", stats.pf_useless);

  uint64_t total_downstream_demands = stats.fill.total();
  for (std::size_t cpu = 0; cpu < NUM_CPUS; ++cpu)
    total_downstream_demands -= stats.fill.value_or(std::pair{access_type::PREFETCH, cpu}, fill_value_type{});

  statsmap.emplace("miss latency", std::ceil(stats.total_miss_latency_cycles) / std::ceil(total_downstream_demands));
  for (const auto type : {access_type::LOAD, access_type::RFO, access_type::PREFETCH, access_type::WRITE, access_type::TRANSLATION}) {
    std::vector<hits_value_type> hits;
    std::vector<misses_value_type> misses;
    std::vector<miss_merge_value_type> miss_merges;

    for (std::size_t cpu = 0; cpu < NUM_CPUS; ++cpu) {
      hits.push_back(stats.hits.value_or(std::pair{type, cpu}, hits_value_type{}));
      misses.push_back(stats.misses.value_or(std::pair{type, cpu}, misses_value_type{}));
      miss_merges.push_back(stats.miss_merge.value_or(std::pair{type, cpu}, miss_merge_value_type{}));
    }

    statsmap.emplace(access_type_names.at(champsim::to_underlying(type)), nlohmann::json{{"hit", hits}, {"miss", misses}, {"miss_merge", miss_merges}});
  }

  j = statsmap;
}

void to_json(nlohmann::json& j, const DRAM_CHANNEL::stats_type stats)
{
  j = nlohmann::json{{"RQ ROW_BUFFER_HIT", stats.RQ_ROW_BUFFER_HIT},
                     {"RQ ROW_BUFFER_MISS", stats.RQ_ROW_BUFFER_MISS},
                     {"WQ ROW_BUFFER_HIT", stats.WQ_ROW_BUFFER_HIT},
                     {"WQ ROW_BUFFER_MISS", stats.WQ_ROW_BUFFER_MISS},
                     {"AVG DBUS CONGESTED CYCLE", (std::ceil(stats.dbus_cycle_congested) / std::ceil(stats.dbus_count_congested))},
                     {"REFRESHES ISSUED", stats.refresh_cycles}};
}

namespace champsim
{
void to_json(nlohmann::json& j, const champsim::phase_stats stats)
{
  std::map<std::string, nlohmann::json> roi_stats;
  roi_stats.emplace("cores", stats.roi_cpu_stats);
  roi_stats.emplace("DRAM", stats.roi_dram_stats);
  for (auto x : stats.roi_cache_stats) {
    roi_stats.emplace(x.name, x);
  }

  std::map<std::string, nlohmann::json> sim_stats;
  sim_stats.emplace("cores", stats.sim_cpu_stats);
  sim_stats.emplace("DRAM", stats.sim_dram_stats);
  for (auto x : stats.sim_cache_stats) {
    sim_stats.emplace(x.name, x);
  }

  std::map<std::string, nlohmann::json> statsmap{{"name", stats.name}, {"traces", stats.trace_names}};
  statsmap.emplace("roi", roi_stats);
  statsmap.emplace("sim", sim_stats);
  j = statsmap;
}
} // namespace champsim

void champsim::json_printer::print(std::vector<phase_stats>& stats) { stream << nlohmann::json::array_t{std::begin(stats), std::end(stats)}; }
