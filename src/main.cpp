#include "kernlab/vm.hpp"
#include "kernlab/scheduler.hpp"
#include <cstdio>
using namespace kernlab;
int main(){
  std::puts("kernlab demo: COW fork + CFS scheduling");
  VirtualMemory vm(16); AddressSpace parent(1), child(2);
  vm.Register(parent); vm.Register(child);
  for(uint64_t v=0;v<8;++v) vm.Map(parent,v,true);
  for(uint64_t v=0;v<8;++v) vm.Access(parent,v<<12,true);
  vm.Fork(parent,child);
  auto r=vm.Access(child,0,true);
  std::printf("child write to shared page -> %s (cow_copies=%llu)\n",
    r.first==AccessResult::CowCopied?"copy-on-write":"other",
    (unsigned long long)vm.stats().cow_copies);
  std::vector<TaskSpec> ts;
  for(int i=0;i<8;++i) ts.push_back({i,0,60,i%2?4:0,6,0,1.0,-1,0xF});
  auto s=Scheduler(4,Policy::CFS).Run(ts);
  std::printf("CFS 8 tasks/4 CPUs: makespan=%d jain=%.3f util=%.2f\n",
    s.makespan,s.jain_fairness,s.utilization);
  return 0;
}
