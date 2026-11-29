/*
 * Bingo-style spatial pattern prefetcher adapted to the current ChampSim
 * module API. The compact implementation follows the public Bingo training
 * idea while keeping the current simulator's bounded, typed interface.
 */
#ifndef PREFETCHER_BINGO_L2_H
#define PREFETCHER_BINGO_L2_H

#include <array>
#include <cstdint>

#include "champsim.h"
#include "modules.h"

class bingo_l2 final : public champsim::modules::prefetcher
{
  static constexpr std::size_t PAGE_ENTRIES = 64;
  static constexpr std::size_t PATTERN_ENTRIES = 512;
  static constexpr std::size_t PREFETCH_DEGREE = 2;

  struct page_state {
    uint64_t page = 0;
    uint64_t pattern = 0;
    uint64_t previous_signature = 0;
    uint64_t stamp = 0;
    bool valid = false;
    bool have_previous = false;
  };
  struct pattern_entry {
    uint64_t signature = 0;
    uint64_t stamp = 0;
    std::array<uint8_t, 64> confidence{};
    bool valid = false;
  };

  std::array<page_state, PAGE_ENTRIES> pages{};
  std::array<pattern_entry, PATTERN_ENTRIES> patterns{};
  uint64_t stamp = 0;

  page_state& find_or_allocate_page(uint64_t page);
  pattern_entry& find_or_allocate_pattern(uint64_t signature);
  static uint64_t signature(uint64_t pattern, uint64_t offset);
  static uint64_t block_offset(champsim::address addr);
  void issue_predictions(champsim::address addr, const pattern_entry& entry, uint32_t metadata);

public:
  using prefetcher::prefetcher;

  void prefetcher_initialize();
  uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, bool useful_prefetch,
                                    access_type type, uint32_t metadata_in);
  uint32_t prefetcher_cache_fill(champsim::address addr, long set, long way, uint8_t prefetch,
                                 champsim::address evicted_addr, uint32_t metadata_in);
};

#endif
