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
#include <fstream>
#include <numeric>
#include <string>
#include <vector>
#include <CLI/CLI.hpp>
#include <fmt/core.h>

#include "cache.h" // for CACHE
#include "champsim.h"
#ifndef CHAMPSIM_TEST_BUILD
#include "core_inst.inc"
#endif
#include "defaults.hpp"
#include "environment.h"
#include "event_listeners.h"
#include "ooo_cpu.h" // for O3_CPU
#include "phase_info.h"
#include "stats_printer.h"
#include "tracereader.h"
#include "vmem.h"

namespace champsim
{
std::vector<phase_stats> main(environment& env, std::vector<phase_info>& phases, std::vector<tracereader>& traces);
}

#ifndef CHAMPSIM_TEST_BUILD
using configured_environment = champsim::configured::generated_environment<CHAMPSIM_BUILD>;

const std::size_t NUM_CPUS = configured_environment::num_cpus;

const unsigned BLOCK_SIZE = configured_environment::block_size;
const unsigned PAGE_SIZE = configured_environment::page_size;
#endif
const unsigned LOG2_BLOCK_SIZE = champsim::lg2(BLOCK_SIZE);
const unsigned LOG2_PAGE_SIZE = champsim::lg2(PAGE_SIZE);

#ifndef CHAMPSIM_TEST_BUILD
int main(int argc, char** argv) // NOLINT(bugprone-exception-escape)
{
  configured_environment gen_environment{};

  CLI::App app{"A microarchitecture simulator for research and education"};

  bool knob_cloudsuite{false};
  long long warmup_instructions = 0;
  long long simulation_instructions = std::numeric_limits<long long>::max();
  std::string json_file_name;
  std::vector<std::string> requested_listeners;
  std::vector<std::string> trace_names;
  std::string progress_file;
  uint64_t progress_interval = 10000000;
  champsim::frontend::configuration frontend_config;
  std::string static_code_map;
  bool no_repeat = false;

  app.add_flag("--decoupled", frontend_config.enabled, "Use independent BPU, FTQ and IFU stages");
  app.add_flag("--jcache", frontend_config.jcache, "Enable the retirement-trained stable-path Jcache");
  app.add_flag("--jcache-unbounded", frontend_config.jcache_unbounded,
               "Enable Jcache with no capacity or replacement limit (research upper bound)");
  app.add_flag("--two-path", frontend_config.two_path,
               "Enable the ideal two-candidate Jcache upper-bound model");
  app.add_flag("--frontend-perfect", frontend_config.perfect, "Oracle prediction for validation only");
  app.add_flag("--frontend-perfect-direction", frontend_config.perfect_direction,
               "Oracle conditional direction only; BTB targets remain modeled");
  app.add_flag("--perfect-icache", frontend_config.perfect_icache, "Bypass instruction cache for validation only");
  app.add_flag("--ideal-backend", frontend_config.ideal_backend,
               "Diagnostic upper bound: complete data memory operations immediately");
  app.add_flag("--upstream-perfect", frontend_config.upstream_prediction_disabled, "Disable upstream branch stops for regression control");
  app.add_flag("--no-repeat", no_repeat, "Never wrap to the beginning of a finite trace");
  app.add_option("--code-map", static_code_map, "Static instruction PC/size/type TSV");
  app.add_option("--fetch-blocks", frontend_config.blocks_per_cycle, "BPU and IFU blocks per cycle");
  app.add_option("--ftq-size", frontend_config.ftq_size, "Fetch target queue entries");
  app.add_option("--prediction-latency", frontend_config.prediction_latency, "BPU-to-IFU cycles");
  app.add_option("--btb-latency", frontend_config.btb_latency, "L1 BTB prediction cycles");
  app.add_option("--l0-btb-entries", frontend_config.l0_entries, "L0 BTB entries");
  app.add_option("--l1-btb-entries", frontend_config.l1_entries, "L1 BTB entries");
  app.add_option("--indirect-entries", frontend_config.indirect_entries, "Indirect target predictor entries");
  app.add_option("--indirect-ways", frontend_config.indirect_ways, "Indirect target predictor ways");
  app.add_option("--indirect-targets", frontend_config.indirect_targets, "Targets retained per indirect branch");
  app.add_option("--ras-size", frontend_config.ras_size, "Frontend speculative RAS depth");
  app.add_option("--jcache-entries", frontend_config.jcache_entries, "Jcache entries");
  app.add_option("--jcache-ways", frontend_config.jcache_ways, "Jcache associativity");
  app.add_option("--stable-threshold", frontend_config.stable_threshold, "Stable branch consecutive-outcome threshold");
  app.add_option("--training-threshold", frontend_config.training_threshold, "Matching candidate repetitions before insertion");
  app.add_option("--jcache-max-taken", frontend_config.max_taken, "Taken limit per Jcache entry");

  auto set_heartbeat_callback = [&](auto) {
    for (O3_CPU& cpu : gen_environment.cpu_view()) {
      cpu.show_heartbeat = false;
    }
  };

  app.add_flag("-c,--cloudsuite", knob_cloudsuite, "Read all traces using the cloudsuite format");
  app.add_flag("--hide-heartbeat", set_heartbeat_callback, "Hide the heartbeat output");
  auto* warmup_instr_option = app.add_option("-w,--warmup-instructions", warmup_instructions, "The number of instructions in the warmup phase");
  auto* deprec_warmup_instr_option =
      app.add_option("--warmup_instructions", warmup_instructions, "[deprecated] use --warmup-instructions instead")->excludes(warmup_instr_option);
  auto* sim_instr_option = app.add_option("-i,--simulation-instructions", simulation_instructions,
                                          "The number of instructions in the detailed phase. If not specified, run to the end of the trace.");
  auto* deprec_sim_instr_option =
      app.add_option("--simulation_instructions", simulation_instructions, "[deprecated] use --simulation-instructions instead")->excludes(sim_instr_option);

  auto* json_option =
      app.add_option("--json", json_file_name, "The name of the file to receive JSON output. If no name is specified, stdout will be used")->expected(0, 1);

  app.add_option("--listeners", requested_listeners, "A list of the listeners to be attached to the run");
  app.add_option("--progress-file", progress_file, "Write periodic retired-instruction progress to this file");
  app.add_option("--progress-interval", progress_interval, "Retired instructions between progress records");

  app.add_option("traces", trace_names, "The paths to the traces")->required()->expected(NUM_CPUS)->check(CLI::ExistingFile);

  CLI11_PARSE(app, argc, argv);

  if (frontend_config.enabled && static_code_map.empty())
    throw std::invalid_argument("--decoupled requires --code-map");
  for (O3_CPU& cpu : gen_environment.cpu_view()) {
    cpu.progress_file = progress_file;
    cpu.progress_interval = progress_interval;
    cpu.frontend.configure(frontend_config);
    if (frontend_config.enabled)
      cpu.frontend.config.perfect_direction = true;
    if (frontend_config.enabled) {
      // Only the explicit oracle validator reads dynamic lookahead. Ordinary
      // BPU prediction consumes static bytes and trained predictor state.
      cpu.IN_QUEUE_SIZE = static_cast<long>((frontend_config.ftq_size + frontend_config.prediction_latency + 2)
                                            * champsim::to_underlying(cpu.FETCH_WIDTH));
      cpu.frontend.load_code(static_code_map);
    }
  }

  init_event_listeners(requested_listeners);

  const bool warmup_given = (warmup_instr_option->count() > 0) || (deprec_warmup_instr_option->count() > 0);
  const bool simulation_given = (sim_instr_option->count() > 0) || (deprec_sim_instr_option->count() > 0);

  if (deprec_warmup_instr_option->count() > 0) {
    fmt::print("WARNING: option --warmup_instructions is deprecated. Use --warmup-instructions instead.\n");
  }

  if (deprec_sim_instr_option->count() > 0) {
    fmt::print("WARNING: option --simulation_instructions is deprecated. Use --simulation-instructions instead.\n");
  }

  if (simulation_given && !warmup_given) {
    // Warmup is 20% by default
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
    warmup_instructions = simulation_instructions / 5;
  }

  std::vector<champsim::tracereader> traces;
  std::transform(
      std::begin(trace_names), std::end(trace_names), std::back_inserter(traces),
      [knob_cloudsuite, repeat = simulation_given && !no_repeat, i = uint8_t(0)](auto name) mutable { return get_tracereader(name, i++, knob_cloudsuite, repeat); });

  std::vector<champsim::phase_info> phases{
      {champsim::phase_info{"Warmup", true, warmup_instructions, std::vector<std::size_t>(std::size(trace_names), 0), trace_names},
       champsim::phase_info{"Simulation", false, simulation_instructions, std::vector<std::size_t>(std::size(trace_names), 0), trace_names}}};

  for (auto& p : phases) {
    std::iota(std::begin(p.trace_index), std::end(p.trace_index), 0);
  }

  fmt::print("\n*** ChampSim Multicore Out-of-Order Simulator ***\nWarmup Instructions: {}\nSimulation Instructions: {}\nNumber of CPUs: {}\nPage size: {}\n\n",
             phases.at(0).length, phases.at(1).length, std::size(gen_environment.cpu_view()), PAGE_SIZE);

  auto phase_stats = champsim::main(gen_environment, phases, traces);

  fmt::print("\nChampSim completed all CPUs\n\n");

  champsim::plain_printer{std::cout}.print(phase_stats);

  for (CACHE& cache : gen_environment.cache_view()) {
    cache.impl_prefetcher_final_stats();
  }

  for (CACHE& cache : gen_environment.cache_view()) {
    cache.impl_replacement_final_stats();
  }

  if (json_option->count() > 0) {
    if (json_file_name.empty()) {
      champsim::json_printer{std::cout}.print(phase_stats);
    } else {
      std::ofstream json_file{json_file_name};
      champsim::json_printer{json_file}.print(phase_stats);
    }
  }

  return 0;
}
#endif
