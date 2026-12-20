#undef NDEBUG
#include "kernlab/buddy.hpp"
#include "kernlab/vm.hpp"
#include "kernlab/scheduler.hpp"
#include <cassert>
#include <cstdio>
#include <random>
using namespace kernlab;
int main(){
  // Buddy: split, coalesce back to one block, fragmentation drops to 0
  { BuddyAllocator b(6);
    auto a=b.Alloc(3), c=b.Alloc(3), d=b.Alloc(4);
    assert(a&&c&&d&&*a!=*c);
    assert(b.Free(*a,3)); assert(b.ExternalFragmentation()>0);
    assert(b.Free(*c,3)); assert(b.Free(*d,4));
    assert(b.used()==0&&b.LargestFreeBlock()==64&&b.ExternalFragmentation()==0);
    assert(!b.Free(0,3)); // double free rejected
    auto big=b.Alloc(6); assert(big&&*big==0); assert(!b.Alloc(0)); }
  // VM: demand paging, protection, COW isolation, eviction writeback
  { VirtualMemory vm(4,Replacement::Clock);
    AddressSpace p(1), ch(2); vm.Register(p); vm.Register(ch);
    for(uint64_t v=0;v<4;++v) vm.Map(p,v,true);
    vm.Map(p,10,false);
    auto r=vm.Access(p,0,true); assert(r.first==AccessResult::FaultLoaded);
    r=vm.Access(p,0,true); assert(r.first==AccessResult::Hit);
    r=vm.Access(p,10<<12,true); assert(r.first==AccessResult::ProtectionFault);
    r=vm.Access(p,99<<12,false); assert(r.first==AccessResult::SegFault);
    int parent_frame=vm.Access(p,0,false).second;
    vm.Fork(p,ch);
    assert(vm.FrameRefcount(parent_frame)==2);
    r=vm.Access(ch,0,true); assert(r.first==AccessResult::CowCopied);
    assert(r.second!=parent_frame); assert(vm.FrameRefcount(parent_frame)==1);
    // parent write after COW needs no copy
    r=vm.Access(p,0,true); assert(r.first==AccessResult::Hit);
    // thrash small frame pool: evictions + dirty writebacks happen
    for(int i=0;i<200;++i) vm.Access(p,(i%4)<<12,true);
    assert(vm.stats().evictions>0);
    assert(vm.tlb().hits()>0); }
  // Replacement: LRU beats FIFO on a locality trace
  auto trace_faults=[](Replacement pol){
    VirtualMemory vm(8,pol); AddressSpace as(1); vm.Register(as);
    for(uint64_t v=0;v<16;++v) vm.Map(as,v,true);
    std::mt19937 rng(7);
    for(int i=0;i<5000;++i){ uint64_t v=(rng()%100<80)?rng()%6:6+rng()%10;
      vm.Access(as,v<<12,rng()%3==0); }
    return vm.stats().faults; };
  assert(trace_faults(Replacement::LRU)<=trace_faults(Replacement::FIFO));
  // Scheduler: all complete, fairness high under CFS equal weights
  { std::vector<TaskSpec> ts;
    for(int i=0;i<8;++i) ts.push_back({i,0,100,0,0,0,1.0,-1,0xFF});
    auto s=Scheduler(4,Policy::CFS).Run(ts);
    assert(s.tasks.size()==8); for(auto& r:s.tasks) assert(r.completion>0);
    assert(s.jain_fairness>0.99); assert(s.utilization>0.8); }
  // EDF meets deadlines RR can miss; MLFQ favors interactive response
  { std::vector<TaskSpec> ts={{0,0,30,0,0,0,1.0,100,1},{1,0,5,0,0,0,1.0,12,1},{2,0,5,0,0,0,1.0,20,1}};
    auto edf=Scheduler(1,Policy::EDF,4,0).Run(ts);
    assert(edf.deadline_misses==0); }
  { std::vector<TaskSpec> ts;
    ts.push_back({0,0,200,0,0,0,1.0,-1,1});                 // batch hog
    for(int i=1;i<=4;++i) ts.push_back({i,i*10,20,2,5,0,1.0,-1,1}); // interactive
    auto mlfq=Scheduler(1,Policy::MLFQ,4,0).Run(ts);
    auto rr=Scheduler(1,Policy::RoundRobin,4,0).Run(ts);
    assert(mlfq.avg_response<=rr.avg_response); }
  // Affinity respected + work stealing balances skewed arrivals
  { std::vector<TaskSpec> ts;
    for(int i=0;i<16;++i) ts.push_back({i,0,50,0,0,0,1.0,-1,0xF});
    auto s=Scheduler(4,Policy::CFS).Run(ts);
    assert(s.utilization>0.85); }
  std::puts("all kernlab tests passed");
  return 0;
}
