#include <catch.hpp>

#include "frontend.h"

namespace
{
ooo_model_instr branch(uint64_t pc, uint64_t target, bool taken = true, bool conditional = false)
{
  input_instr raw{};
  raw.ip = pc;
  raw.is_branch = 1;
  raw.branch_taken = static_cast<unsigned char>(taken);
  raw.destination_registers[0] = champsim::REG_INSTRUCTION_POINTER;
  if (conditional) {
    raw.source_registers[0] = champsim::REG_INSTRUCTION_POINTER;
    raw.source_registers[1] = champsim::REG_FLAGS;
  }
  ooo_model_instr result{0, raw};
  result.branch_target = champsim::address{taken ? target : 0};
  result.frontend_block_start = true;
  return result;
}
} // namespace

TEST_CASE("A cold BPU never learns an outcome from static instruction bytes", "[frontend]")
{
  champsim::frontend::model fe;
  champsim::frontend::configuration cfg;
  cfg.enabled = true;
  fe.configure(cfg);
  fe.add_code({0x1000, 4, BRANCH_DIRECT_JUMP});
  fe.prediction_pc = 0x1000;
  fe.pc_valid = true;
  auto cold = fe.predict(16, 0);
  REQUIRE(cold);
  REQUIRE_FALSE(cold->instructions.front().taken);
  REQUIRE(cold->next == 0x1004);
  auto observed = branch(0x1000, 0x2000);
  fe.resolve(observed);
  fe.prediction_pc = 0x1000;
  auto trained = fe.predict(16, 1);
  REQUIRE(trained->instructions.front().taken);
  REQUIRE(trained->next == 0x2000);
}

TEST_CASE("BTB training preserves a target through a not-taken observation", "[frontend]")
{
  champsim::frontend::model fe;
  champsim::frontend::configuration cfg;
  cfg.enabled = true;
  fe.configure(cfg);
  fe.add_code({0x1000, 4, BRANCH_CONDITIONAL});
  fe.resolve(branch(0x1000, 0x2000, true, true));
  fe.resolve(branch(0x1000, 0x2000, false, true));
  fe.prediction_pc = 0x1000;
  fe.pc_valid = true;
  auto prediction = fe.predict(16, 0);
  REQUIRE(prediction->instructions.front().btb_hit);
  REQUIRE(prediction->instructions.front().target == 0x2000);
}

TEST_CASE("Jcache training requires repeated committed paths and respects finite capacity", "[frontend]")
{
  champsim::frontend::model fe;
  champsim::frontend::configuration cfg;
  cfg.enabled = cfg.jcache = true;
  cfg.jcache_entries = cfg.jcache_ways = 1;
  cfg.max_instructions = 2;
  fe.configure(cfg);
  fe.add_code({0x1000, 4, BRANCH_DIRECT_JUMP});
  fe.add_code({0x2000, 4, BRANCH_DIRECT_JUMP});
  auto observe = [&fe](uint64_t start, uint64_t target) {
    fe.retire(branch(start, target));
    auto terminal = branch(target, start);
    terminal.frontend_block_start = false;
    fe.retire(terminal);
  };
  observe(0x1000, 0x2000);
  REQUIRE(fe.cache_size() == 0);
  observe(0x1000, 0x2000);
  REQUIRE(fe.lookup_cache(0x1000));
  observe(0x2000, 0x1000);
  observe(0x2000, 0x1000);
  REQUIRE(fe.cache_size() == 1);
  REQUIRE_FALSE(fe.lookup_cache(0x1000));
  REQUIRE(fe.lookup_cache(0x2000));
  REQUIRE(fe.stats.jcache_evictions == 1);
  fe.invalidate(0x2000);
  REQUIRE(fe.cache_size() == 0);
}

TEST_CASE("A lone terminal taken is rejected and terminal direction does not reset path training", "[frontend]")
{
  champsim::frontend::model fe;
  champsim::frontend::configuration cfg;
  cfg.enabled = cfg.jcache = true;
  cfg.max_instructions = 2;
  fe.configure(cfg);
  fe.add_code({0x1000, 4, BRANCH_DIRECT_JUMP});
  fe.add_code({0x2000, 4, BRANCH_CONDITIONAL});
  auto terminal = branch(0x2000, 0x3000, true, true);
  fe.retire(terminal);
  fe.retire(terminal);
  REQUIRE(fe.cache_size() == 0);
  terminal.frontend_block_start = false;
  fe.retire(branch(0x1000, 0x2000));
  fe.retire(terminal);
  REQUIRE(fe.cache_size() == 0);
  terminal.branch_taken = false;
  terminal.branch_target = champsim::address{};
  fe.retire(branch(0x1000, 0x2000));
  fe.retire(terminal);
  REQUIRE(fe.lookup_cache(0x1000));
  REQUIRE(fe.lookup_cache(0x1000)->next == 0x2004);
}

TEST_CASE("A redirect restores history and RAS and discards younger FTQ entries", "[frontend]")
{
  champsim::frontend::model fe;
  champsim::frontend::configuration cfg;
  cfg.enabled = true;
  fe.configure(cfg);
  fe.add_code({0x1000, 4, BRANCH_CONDITIONAL});
  fe.speculative.history = 0xdead;
  fe.speculative.ras = {4, 8, 12};
  fe.ftq.emplace_back();
  auto observed = branch(0x1000, 0x2000, true, true);
  observed.frontend_history_before = 5;
  observed.frontend_ras_before = {64, 128};
  fe.blocked_instruction = observed.instr_id;
  fe.redirect(observed, 10);
  REQUIRE(fe.speculative.history == 11);
  REQUIRE(fe.speculative.ras == std::vector<uint64_t>{64, 128});
  REQUIRE(fe.ftq.empty());
  REQUIRE_FALSE(fe.blocked_instruction);
  REQUIRE(fe.prediction_pc == 0x2000);
}

TEST_CASE("A width-truncated Jcache entry ending in an ALU continues at fallthrough", "[frontend]")
{
  champsim::frontend::model fe;
  champsim::frontend::configuration cfg;
  cfg.enabled = cfg.jcache = true;
  cfg.max_instructions = 2;
  cfg.training_threshold = 1;
  fe.configure(cfg);
  fe.add_code({0x1000, 4, BRANCH_DIRECT_JUMP});
  fe.add_code({0x2000, 4, NOT_BRANCH});
  auto jump = branch(0x1000, 0x2000);
  fe.retire(jump);
  input_instr raw{};
  raw.ip = 0x2000;
  ooo_model_instr alu{0, raw};
  fe.retire(alu);
  REQUIRE(fe.lookup_cache(0x1000));
  fe.pc_valid = true;
  fe.prediction_pc = 0x1000;
  auto prediction = fe.predict(16, 0);
  REQUIRE(prediction->cached);
  REQUIRE_FALSE(prediction->instructions.back().taken);
  REQUIRE(prediction->next == 0x2004);
}

TEST_CASE("Late Jcache next-PC correction flushes younger predictions and restores context", "[frontend]")
{
  champsim::frontend::model fe;
  champsim::frontend::configuration cfg;
  cfg.enabled = true;
  fe.configure(cfg);
  champsim::frontend::ftq_entry oldest;
  oldest.next = 0x1000;
  oldest.override_next = 0x2000;
  oldest.override_cycle = 5;
  oldest.after.history = 31;
  oldest.after.ras = {0x3000};
  fe.ftq.push_back(oldest);
  fe.ftq.emplace_back();
  fe.ftq.emplace_back();
  fe.speculative.history = 0xffff;
  fe.apply_overrides(4);
  REQUIRE(fe.ftq.size() == 3);
  fe.apply_overrides(5);
  REQUIRE(fe.ftq.size() == 1);
  REQUIRE(fe.prediction_pc == 0x2000);
  REQUIRE(fe.speculative.history == 31);
  REQUIRE(fe.speculative.ras == std::vector<uint64_t>{0x3000});
  REQUIRE(fe.stats.flushed_ftq == 2);
  REQUIRE(fe.stats.predictor_overrides == 1);
}

TEST_CASE("Ideal two-path Jcache retains two trained paths and validates both", "[frontend]")
{
  champsim::frontend::model fe;
  champsim::frontend::configuration cfg;
  cfg.enabled = cfg.jcache = cfg.jcache_unbounded = cfg.two_path = true;
  cfg.training_threshold = 1;
  cfg.stable_threshold = 1;
  cfg.max_instructions = 4;
  fe.configure(cfg);
  fe.add_code({0x1000, 4, BRANCH_CONDITIONAL});
  fe.add_code({0x1004, 4, BRANCH_DIRECT_JUMP});
  fe.add_code({0x2000, 4, BRANCH_DIRECT_JUMP});
  fe.add_code({0x3000, 4, BRANCH_DIRECT_JUMP});
  fe.add_code({0x4000, 4, BRANCH_CONDITIONAL});

  auto observe_bias = [&fe](bool taken) {
    auto value = branch(0x1000, taken ? 0x2000 : 0x1004, taken, true);
    value.frontend_block_start = false;
    fe.retire(value);
  };
  auto observe_a = [&fe] {
    auto first = branch(0x1000, 0x2000, true, true);
    auto second = branch(0x2000, 0x4000);
    auto terminal = branch(0x4000, 0x5000, false, true);
    second.frontend_block_start = terminal.frontend_block_start = false;
    fe.retire(first);
    fe.retire(second);
    fe.retire(terminal);
  };
  auto observe_b = [&fe] {
    auto first = branch(0x1000, 0x1004, false, true);
    auto second = branch(0x1004, 0x3000);
    auto third = branch(0x3000, 0x4000);
    auto terminal = branch(0x4000, 0x5000, false, true);
    second.frontend_block_start = third.frontend_block_start = terminal.frontend_block_start = false;
    fe.retire(first);
    fe.retire(second);
    fe.retire(third);
    fe.retire(terminal);
  };

  observe_bias(true);
  observe_bias(true);
  observe_a();
  observe_bias(false);
  observe_bias(false);
  observe_b();

  auto path_a = std::deque<ooo_model_instr>{branch(0x1000, 0x2000, true, true), branch(0x2000, 0x4000),
                                            branch(0x4000, 0x5000, false, true)};
  fe.prediction_pc = 0x1000;
  fe.pc_valid = true;
  auto alternate = fe.predict(16, 0, &path_a);
  REQUIRE(alternate);
  REQUIRE(alternate->cached);
  REQUIRE(alternate->two_path);
  REQUIRE(alternate->instructions.size() == 3);
  REQUIRE(fe.stats.two_path_alternate_hits == 1);

  auto path_b = std::deque<ooo_model_instr>{branch(0x1000, 0x1004, false, true), branch(0x1004, 0x3000),
                                            branch(0x3000, 0x4000), branch(0x4000, 0x5000, false, true)};
  fe.ftq.clear();
  fe.jcache_stream.clear();
  fe.speculative = {};
  fe.oracle_pending = 0;
  fe.prediction_pc = 0x1000;
  auto primary = fe.predict(16, 1, &path_b);
  REQUIRE(primary);
  REQUIRE(primary->cached);
  REQUIRE(primary->two_path);
  REQUIRE(primary->instructions.size() == 4);
  REQUIRE(fe.stats.two_path_primary_hits == 1);
}
