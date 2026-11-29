#include "bingo_l2.h"

#include <algorithm>

#include "cache.h"

namespace
{
bool demand_access(access_type type)
{
  return type == access_type::LOAD || type == access_type::RFO;
}
}

void bingo_l2::prefetcher_initialize()
{
  pages = {};
  patterns = {};
  stamp = 0;
}

uint64_t bingo_l2::block_offset(champsim::address addr)
{
  return champsim::block_number{addr}.to<uint64_t>() & 63ULL;
}

uint64_t bingo_l2::signature(uint64_t pattern, uint64_t offset)
{
  uint64_t value = pattern ^ ((offset + 1) * 0x9e3779b97f4a7c15ULL);
  value ^= value >> 30;
  value *= 0xbf58476d1ce4e5b9ULL;
  value ^= value >> 27;
  value *= 0x94d049bb133111ebULL;
  return value ^ (value >> 31);
}

bingo_l2::page_state& bingo_l2::find_or_allocate_page(uint64_t page)
{
  auto found = std::find_if(pages.begin(), pages.end(), [page](const auto& entry) { return entry.valid && entry.page == page; });
  if (found == pages.end()) {
    found = std::min_element(pages.begin(), pages.end(), [](const auto& lhs, const auto& rhs) {
      return lhs.valid == rhs.valid ? lhs.stamp < rhs.stamp : !lhs.valid;
    });
    *found = page_state{};
    found->valid = true;
    found->page = page;
  }
  found->stamp = ++stamp;
  return *found;
}

bingo_l2::pattern_entry& bingo_l2::find_or_allocate_pattern(uint64_t wanted)
{
  auto index = wanted % PATTERN_ENTRIES;
  auto& direct = patterns[index];
  if (!direct.valid || direct.signature == wanted) {
    if (!direct.valid)
      direct = pattern_entry{};
    direct.valid = true;
    direct.signature = wanted;
    direct.stamp = ++stamp;
    return direct;
  }
  auto victim = std::min_element(patterns.begin(), patterns.end(), [](const auto& lhs, const auto& rhs) {
    return lhs.valid == rhs.valid ? lhs.stamp < rhs.stamp : !lhs.valid;
  });
  *victim = pattern_entry{};
  victim->valid = true;
  victim->signature = wanted;
  victim->stamp = ++stamp;
  return *victim;
}

void bingo_l2::issue_predictions(champsim::address addr, const pattern_entry& entry, uint32_t metadata)
{
  auto page = champsim::page_number{addr};
  auto current = block_offset(addr);
  std::size_t issued = 0;
  for (uint64_t offset = 0; offset < 64 && issued < PREFETCH_DEGREE; ++offset) {
    if (entry.confidence[offset] < 2 || offset == current)
      continue;
    auto page_base = champsim::block_number{page.to<uint64_t>() << (LOG2_PAGE_SIZE - LOG2_BLOCK_SIZE)};
    auto pf_addr = champsim::address{page_base + offset};
    if (prefetch_line(pf_addr, true, metadata))
      ++issued;
  }
}

uint32_t bingo_l2::prefetcher_cache_operate(champsim::address addr, champsim::address /*ip*/, uint8_t /*cache_hit*/,
                                            bool /*useful_prefetch*/, access_type type, uint32_t metadata_in)
{
  if (!demand_access(type))
    return metadata_in;
  auto page = champsim::page_number{addr}.to<uint64_t>();
  auto offset = block_offset(addr);
  auto& state = find_or_allocate_page(page);
  auto current_signature = signature(state.pattern, offset);

  if (state.have_previous) {
    auto& learned = find_or_allocate_pattern(state.previous_signature);
    learned.confidence[offset] = std::min<uint8_t>(3, static_cast<uint8_t>(learned.confidence[offset] + 1));
    learned.stamp = ++stamp;
  }

  auto prediction = find_or_allocate_pattern(current_signature);
  issue_predictions(addr, prediction, metadata_in);
  state.pattern |= uint64_t{1} << offset;
  state.previous_signature = current_signature;
  state.have_previous = true;
  state.stamp = ++stamp;
  return metadata_in;
}

uint32_t bingo_l2::prefetcher_cache_fill(champsim::address /*addr*/, long /*set*/, long /*way*/, uint8_t /*prefetch*/,
                                         champsim::address /*evicted_addr*/, uint32_t metadata_in)
{
  return metadata_in;
}
