#include "berti_l1d.h"

#include <algorithm>

#include "cache.h"

namespace
{
bool demand_access(access_type type)
{
  return type == access_type::LOAD || type == access_type::RFO;
}
}

void berti_l1d::prefetcher_initialize()
{
  pages = {};
  stamp = 0;
}

uint64_t berti_l1d::block_offset(champsim::address addr)
{
  return champsim::block_number{addr}.to<uint64_t>() & (PAGE_BLOCKS - 1);
}

berti_l1d::page_state& berti_l1d::find_or_allocate(uint64_t page)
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

bool berti_l1d::issue(champsim::address base, int64_t delta, uint32_t metadata)
{
  if (delta == 0)
    return false;
  auto base_block = champsim::block_number{base};
  auto candidate = base_block + delta;
  auto pf_addr = champsim::address{candidate};
  if (champsim::page_number{pf_addr} != champsim::page_number{base})
    return false;
  return prefetch_line(pf_addr, intern_->get_mshr_occupancy_ratio() < 0.5, metadata);
}

uint32_t berti_l1d::prefetcher_cache_operate(champsim::address addr, champsim::address /*ip*/, uint8_t /*cache_hit*/,
                                             bool /*useful_prefetch*/, access_type type, uint32_t metadata_in)
{
  if (!demand_access(type))
    return metadata_in;

  auto page = champsim::page_number{addr}.to<uint64_t>();
  auto offset = block_offset(addr);
  auto& state = find_or_allocate(page);
  auto was_accessed = (state.accessed & (uint64_t{1} << offset)) != 0;
  if (!was_accessed && state.valid && state.accessed != 0) {
    auto delta = static_cast<int64_t>(offset) - static_cast<int64_t>(state.last_offset);
    if (delta != 0) {
      if (delta == state.last_delta)
        state.confidence = std::min<uint8_t>(3, static_cast<uint8_t>(state.confidence + 1));
      else {
        state.last_delta = delta;
        state.confidence = 1;
      }
      if (state.confidence >= 2) {
        for (std::size_t degree = 1; degree <= PREFETCH_DEGREE; ++degree)
          issue(addr, delta * static_cast<int64_t>(degree), metadata_in);
      }
    }
  }
  state.accessed |= uint64_t{1} << offset;
  state.last_offset = offset;
  state.stamp = ++stamp;
  return metadata_in;
}

uint32_t berti_l1d::prefetcher_cache_fill(champsim::address /*addr*/, long /*set*/, long /*way*/, uint8_t /*prefetch*/,
                                          champsim::address /*evicted_addr*/, uint32_t metadata_in)
{
  return metadata_in;
}
