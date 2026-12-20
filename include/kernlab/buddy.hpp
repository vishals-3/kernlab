#pragma once
#include <cstdint>
#include <optional>
#include <set>
#include <vector>
#include <algorithm>
namespace kernlab {
// Buddy allocator over 2^max_order frames. Split on alloc, coalesce with
// buddy (addr ^ size) on free. Tracks external fragmentation.
class BuddyAllocator {
 public:
  explicit BuddyAllocator(int max_order=10):max_order_(max_order),total_(1<<max_order){
    free_.resize(max_order_+1); free_[max_order_].insert(0);
    allocated_.assign(total_,false);
  }
  std::optional<int> Alloc(int order){
    if(order<0||order>max_order_) return std::nullopt;
    int o=order; while(o<=max_order_ && free_[o].empty()) ++o;
    if(o>max_order_) return std::nullopt;
    int addr=*free_[o].begin(); free_[o].erase(free_[o].begin());
    while(o>order){ --o; free_[o].insert(addr+(1<<o)); } // right buddy free
    for(int i=0;i<(1<<order);++i) allocated_[addr+i]=true;
    used_+=1<<order; return addr;
  }
  bool Free(int addr,int order){
    if(order<0||order>max_order_||addr<0||addr+(1<<order)>total_) return false;
    if(addr & ((1<<order)-1)) return false;
    for(int i=0;i<(1<<order);++i){ if(!allocated_[addr+i]) return false; allocated_[addr+i]=false; }
    used_-=1<<order;
    int o=order;
    while(o<max_order_){
      int buddy=addr ^ (1<<o);
      auto it=free_[o].find(buddy);
      if(it==free_[o].end()) break;
      free_[o].erase(it); addr=std::min(addr,buddy); ++o;
    }
    free_[o].insert(addr); return true;
  }
  int total() const { return total_; }
  int used() const { return used_; }
  int LargestFreeBlock() const {
    for(int o=max_order_;o>=0;--o) if(!free_[o].empty()) return 1<<o; return 0;
  }
  // 0 = all free space contiguous, ->1 = free space shattered
  double ExternalFragmentation() const {
    int free_frames=total_-used_; if(free_frames==0) return 0.0;
    return 1.0 - double(LargestFreeBlock())/free_frames;
  }
 private:
  int max_order_, total_, used_=0;
  std::vector<std::set<int>> free_;
  std::vector<bool> allocated_;
};
} // namespace kernlab
