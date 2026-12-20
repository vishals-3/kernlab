#include "kernlab/buddy.hpp"
#include "kernlab/vm.hpp"
#include "kernlab/scheduler.hpp"
#include <cstdio>
#include <random>
using namespace kernlab;
int main(){
  std::printf("== scheduler: 64 tasks (mixed batch/interactive), 4 CPUs ==\n");
  std::vector<TaskSpec> ts; std::mt19937 rng(42);
  for(int i=0;i<64;++i){
    bool interactive=i%3==0;
    ts.push_back({i,int(rng()%50),interactive?40:200,interactive?3:0,interactive?8:0,
                  0,interactive?2.0:1.0,-1,0xF});
  }
  for(auto [name,pol]:{std::pair{"CFS",Policy::CFS},{"MLFQ",Policy::MLFQ},
                       {"EDF",Policy::EDF},{"RR",Policy::RoundRobin}}){
    auto s=Scheduler(4,pol).Run(ts);
    std::printf("%-5s makespan=%d avg_turnaround=%.1f avg_response=%.1f util=%.2f switches=%d migrations=%d\n",
      name,s.makespan,s.avg_turnaround,s.avg_response,s.utilization,s.context_switches,s.migrations);
  }
  std::printf("\n== VM: 200k accesses, 80/20 locality, 32 frames, 128 pages ==\n");
  for(auto [name,pol]:{std::pair{"Clock",Replacement::Clock},{"LRU",Replacement::LRU},{"FIFO",Replacement::FIFO}}){
    VirtualMemory vm(32,pol); AddressSpace as(1); vm.Register(as);
    for(uint64_t v=0;v<128;++v) vm.Map(as,v,true);
    std::mt19937 r2(7);
    for(int i=0;i<200000;++i){ uint64_t v=(r2()%100<80)?r2()%24:24+r2()%104;
      vm.Access(as,(v<<12)|(r2()&0xFFF),r2()%3==0); }
    auto& s=vm.stats();
    std::printf("%-5s faults=%llu (%.2f%%) evictions=%llu writebacks=%llu tlb_hit=%.1f%%\n",name,
      (unsigned long long)s.faults,100.0*s.faults/s.accesses,
      (unsigned long long)s.evictions,(unsigned long long)s.writebacks,
      100.0*vm.tlb().hits()/(vm.tlb().hits()+vm.tlb().misses()));
  }
  std::printf("\n== buddy allocator: random alloc/free, 1024 frames ==\n");
  { BuddyAllocator b(10); std::mt19937 r3(3);
    std::vector<std::pair<int,int>> live;
    int failed=0;
    for(int i=0;i<20000;++i){
      if(live.empty()||r3()%100<55){ int o=r3()%5;
        if(auto a=b.Alloc(o)) live.push_back({*a,o}); else failed++; }
      else { int k=r3()%live.size(); b.Free(live[k].first,live[k].second); live.erase(live.begin()+k); }
    }
    std::printf("used=%d/1024 largest_free=%d external_fragmentation=%.3f alloc_failures=%d\n",
      b.used(),b.LargestFreeBlock(),b.ExternalFragmentation(),failed);
    for(auto& [a,o]:live) b.Free(a,o);
    std::printf("after freeing all: largest_free=%d fragmentation=%.3f (full coalescing)\n",
      b.LargestFreeBlock(),b.ExternalFragmentation()); }
  return 0;
}
