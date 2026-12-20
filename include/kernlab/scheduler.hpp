#pragma once
#include <cstdint>
#include <vector>
#include <algorithm>
#include <cmath>
#include <numeric>
namespace kernlab {
// Multi-core CPU scheduler simulator: per-CPU runqueues, work stealing,
// I/O blocking/wakeup, affinity masks, context-switch cost.
// Policies: CFS (weighted vruntime), MLFQ (aging/boost), EDF, RoundRobin.
enum class Policy{ CFS, MLFQ, EDF, RoundRobin };
struct TaskSpec{
  int id=0, arrival=0, burst=10;          // burst = total CPU ticks needed
  int io_every=0, io_duration=0;          // block for io_duration every io_every CPU ticks
  int priority=0;                          // MLFQ initial level / nice-ish
  double weight=1.0;                       // CFS weight
  int deadline=-1;                         // absolute tick, -1 = none
  uint32_t affinity=0xFFFFFFFFu;
};
struct TaskResult{ int id, completion, turnaround, response, waiting, migrations; bool deadline_missed; double cpu_share; };
struct SchedStats{
  std::vector<TaskResult> tasks;
  double avg_turnaround=0, avg_response=0, jain_fairness=0, utilization=0;
  int context_switches=0, migrations=0, deadline_misses=0, makespan=0;
};
struct RT{
  TaskSpec s; int remaining, cpu_done=0, since_io=0, level, quantum_used=0;
  double vruntime=0; int first_run=-1, completion=-1, cpu=-1, migrations=0, blocked_until=-1;
  bool arrived=false, done=false;
};
class Scheduler {
 public:
  Scheduler(int cpus,Policy pol,int quantum=4,int switch_cost=1)
    :cpus_(cpus),pol_(pol),quantum_(quantum),switch_cost_(switch_cost){}
  SchedStats Run(std::vector<TaskSpec> specs){
    std::vector<RT> t;
    for(auto& s:specs) t.push_back({s,s.burst,0,0,std::clamp(s.priority,0,3),0,0.0,-1,-1,-1,0,-1,false,false});
    std::vector<std::vector<int>> rq(cpus_);
    std::vector<int> running(cpus_,-1), switch_left(cpus_,0);
    SchedStats st; int done=0, tick=0; long busy=0;
    auto enqueue=[&](int ti){
      // least-loaded CPU allowed by affinity
      int best=-1; size_t bestn=SIZE_MAX;
      for(int c=0;c<cpus_;++c) if(t[ti].s.affinity>>c&1u){
        size_t n=rq[c].size()+(running[c]>=0?1:0);
        if(n<bestn){ bestn=n; best=c; } }
      if(best<0) best=0;
      if(t[ti].cpu>=0&&t[ti].cpu!=best){ t[ti].migrations++; st.migrations++; }
      t[ti].cpu=best; rq[best].push_back(ti);
    };
    auto pick=[&](int c)->int{
      if(rq[c].empty()) return -1;
      int best=0;
      for(size_t i=1;i<rq[c].size();++i){
        RT& a=t[rq[c][i]]; RT& b=t[rq[c][best]]; bool better=false;
        switch(pol_){
          case Policy::CFS: better=a.vruntime<b.vruntime; break;
          case Policy::MLFQ: better=a.level<b.level||(a.level==b.level&&a.vruntime<b.vruntime); break;
          case Policy::EDF: { int da=a.s.deadline<0?INT32_MAX:a.s.deadline;
                              int db=b.s.deadline<0?INT32_MAX:b.s.deadline; better=da<db; } break;
          case Policy::RoundRobin: better=false; break; // FIFO order
        }
        if(better) best=int(i);
      }
      int ti=rq[c][best]; rq[c].erase(rq[c].begin()+best); return ti;
    };
    while(done<int(t.size()) && tick<10000000){
      for(size_t i=0;i<t.size();++i){
        if(!t[i].arrived&&t[i].s.arrival<=tick){ t[i].arrived=true;
          // CFS: new tasks start at min vruntime so they can't monopolize
          double mn=1e18; for(auto& x:t) if(x.arrived&&!x.done) mn=std::min(mn,x.vruntime);
          t[i].vruntime=(mn>1e17?0:mn); enqueue(int(i)); }
        if(t[i].blocked_until==tick){ t[i].blocked_until=-1; enqueue(int(i)); }
      }
      if(pol_==Policy::MLFQ && tick>0 && tick%100==0) // priority boost vs starvation
        for(auto& x:t) if(x.arrived&&!x.done) x.level=0;
      for(int c=0;c<cpus_;++c){
        if(switch_left[c]>0){ switch_left[c]--; continue; }
        if(running[c]<0){
          if(rq[c].empty()){ // work stealing from busiest queue
            int src=-1; size_t most=1;
            for(int o=0;o<cpus_;++o) if(o!=c&&rq[o].size()>most){
              // only steal affinity-compatible tasks
              bool ok=false; for(int ti:rq[o]) if(t[ti].s.affinity>>c&1u) ok=true;
              if(ok){ most=rq[o].size(); src=o; } }
            if(src>=0){
              for(size_t i=rq[src].size();i-- >0;) if(t[rq[src][i]].s.affinity>>c&1u){
                int ti=rq[src][i]; rq[src].erase(rq[src].begin()+i);
                t[ti].cpu=c; t[ti].migrations++; st.migrations++; rq[c].push_back(ti); break; }
            }
          }
          running[c]=pick(c);
          if(running[c]>=0){ st.context_switches++; switch_left[c]=std::max(0,switch_cost_-1); // dispatch tick itself is the switch cost
            t[running[c]].quantum_used=0;
            if(t[running[c]].first_run<0) t[running[c]].first_run=tick;
            continue; }
        }
        if(running[c]>=0 && !rq[c].empty()){
          // Arrival/wakeup preemption: higher-priority waiter displaces runner.
          RT& cur=t[running[c]]; bool pre=false;
          for(int ti:rq[c]){ RT& w=t[ti];
            if(pol_==Policy::MLFQ&&w.level<cur.level) pre=true;
            if(pol_==Policy::EDF&&w.s.deadline>=0&&(cur.s.deadline<0||w.s.deadline<cur.s.deadline)) pre=true;
            if(pol_==Policy::CFS&&w.vruntime+6.0<cur.vruntime) pre=true;
          }
          if(pre){ rq[c].push_back(running[c]); running[c]=-1; continue; }
        }
        if(running[c]>=0){
          RT& x=t[running[c]]; busy++;
          x.remaining--; x.cpu_done++; x.since_io++; x.quantum_used++;
          x.vruntime += 1.0/std::max(0.01,x.s.weight);
          bool preempt=false;
          if(pol_==Policy::RoundRobin&&x.quantum_used>=quantum_) preempt=true;
          if(pol_==Policy::MLFQ&&x.quantum_used>=(1<<x.level)*4){ x.level=std::min(3,x.level+1); preempt=true; }
          if(pol_==Policy::CFS&&!rq[c].empty()){
            double mn=1e18; for(int ti:rq[c]) mn=std::min(mn,t[ti].vruntime);
            if(x.vruntime>mn+6.0) preempt=true; // granularity threshold
          }
          if(x.remaining<=0){ x.done=true; x.completion=tick+1; done++; running[c]=-1; }
          else if(x.s.io_every>0&&x.since_io>=x.s.io_every){
            x.since_io=0; x.blocked_until=tick+1+x.s.io_duration;
            if(pol_==Policy::MLFQ) x.level=std::max(0,x.level-1); // I/O-bound stays interactive
            running[c]=-1;
          } else if(preempt){ int ti=running[c]; running[c]=-1; rq[c].push_back(ti); }
        }
      }
      tick++;
    }
    st.makespan=tick;
    st.utilization=cpus_?double(busy)/(double(cpus_)*std::max(1,tick)):0;
    double sum_share=0,sum_sq=0;
    for(auto& x:t){
      TaskResult r{x.s.id,x.completion,x.completion-x.s.arrival,
        x.first_run-x.s.arrival,(x.completion-x.s.arrival)-x.s.burst,
        x.migrations,x.s.deadline>=0&&x.completion>x.s.deadline,
        double(x.cpu_done)};
      if(r.deadline_missed) st.deadline_misses++;
      st.avg_turnaround+=r.turnaround; st.avg_response+=r.response;
      sum_share+=r.cpu_share; sum_sq+=r.cpu_share*r.cpu_share;
      st.tasks.push_back(r);
    }
    if(!t.empty()){ st.avg_turnaround/=t.size(); st.avg_response/=t.size();
      st.jain_fairness=sum_sq>0?(sum_share*sum_share)/(t.size()*sum_sq):1.0; }
    return st;
  }
 private:
  int cpus_; Policy pol_; int quantum_, switch_cost_;
};
} // namespace kernlab
