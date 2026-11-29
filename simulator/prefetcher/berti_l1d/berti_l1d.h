/*
 * Berti-style local-delta prefetcher adapted to the current ChampSim module API.
 * The implementation is an independent adaptation of the public algorithm;
 * no source file from the GPLv3 artifact is copied into this tree.
 */
#ifndef PREFETCHER_BERTI_L1D_H
#define PREFETCHER_BERTI_L1D_H

#include <array>
#include <cstdint>

#include "champsim.h"
#include "modules.h"

class berti_l1d final : public champsim::modules::prefetcher
{
  static constexpr std::size_t PAGE_ENTRIES = 64;
  // The current w16 configuration uses 4 KiB pages and 64 B lines.
  static constexpr std::size_t PAGE_BLOCKS = 64;
  static constexpr std::size_t PREFETCH_DEGREE = 2;

  struct page_state {
    uint64_t page = 0;
    uint64_t accessed = 0;
    uint64_t stamp = 0;
    int64_t last_delta = 0;
    uint64_t last_offset = 0;
    uint8_t confidence = 0;
    bool valid = false;
  };

  std::array<page_state, PAGE_ENTRIES> pages{};
  uint64_t stamp = 0;

  page_state& find_or_allocate(uint64_t page);
  static uint64_t block_offset(champsim::address addr);
  bool issue(champsim::address base, int64_t delta, uint32_t metadata);

public:
  using prefetcher::prefetcher;

  void prefetcher_initialize();
  uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, bool useful_prefetch,
                                    access_type type, uint32_t metadata_in);
  uint32_t prefetcher_cache_fill(champsim::address addr, long set, long way, uint8_t prefetch,
                                 champsim::address evicted_addr, uint32_t metadata_in);
};

#endif
