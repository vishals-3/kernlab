#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>
#include <optional>
#include <algorithm>
namespace kernlab {
// Virtual memory: 4-level radix page table (9 bits/level, 4KiB pages),
// set-associative TLB with ASIDs, demand paging from swap, Clock/LRU/FIFO
// replacement, dirty writeback accounting, copy-on-write fork.
struct PTE {
  int frame=-1; int swap_slot=-1;
  bool present=false, writable=false, cow=false, dirty=false, referenced=false;
  uint64_t last_use=0;
};
struct PageTableNode { std::unordered_map<int,PageTableNode*> child; std::unordered_map<int,PTE> leaf; };
class AddressSpace {
 public:
  explicit AddressSpace(int asid):asid_(asid){}
  ~AddressSpace(){ Destroy(&root_); }
  AddressSpace(const AddressSpace&)=delete; AddressSpace& operator=(const AddressSpace&)=delete;
  int asid() const { return asid_; }
  PTE* Lookup(uint64_t vpn, bool create=false){
    PageTableNode* n=&root_;
    for(int lvl=3;lvl>=1;--lvl){
      int idx=(vpn>>(lvl*9))&0x1FF;
      auto it=n->child.find(idx);
      if(it==n->child.end()){ if(!create) return nullptr; it=n->child.emplace(idx,new PageTableNode()).first; nodes_++; }
      n=it->second;
    }
    int idx=vpn&0x1FF;
    auto it=n->leaf.find(idx);
    if(it==n->leaf.end()){ if(!create) return nullptr; it=n->leaf.emplace(idx,PTE{}).first; }
    return &it->second;
  }
  template<class F> void ForEachPTE(F&& f){ Walk(&root_,0,3,f); }
  int nodes() const { return nodes_; }
 private:
  template<class F> void Walk(PageTableNode* n,uint64_t prefix,int lvl,F&& f){
    if(lvl==0){ for(auto& [i,p]:n->leaf) f(prefix|uint64_t(i),p); return; }
    for(auto& [i,c]:n->child) Walk(c,prefix|(uint64_t(i)<<(lvl*9)),lvl-1,f);
  }
  void Destroy(PageTableNode* n){ for(auto& [i,c]:n->child){ Destroy(c); delete c; } }
  int asid_; PageTableNode root_; int nodes_=1;
};
struct TLBEntry{ bool valid=false; int asid=-1; uint64_t vpn=0; int frame=-1; bool writable=false; uint64_t stamp=0; };
class TLB {
 public:
  TLB(int sets=16,int ways=4):sets_(sets),ways_(ways),e_(sets*ways){}
  std::optional<TLBEntry> Lookup(int asid,uint64_t vpn){
    int s=vpn%sets_;
    for(int w=0;w<ways_;++w){ auto& e=e_[s*ways_+w];
      if(e.valid&&e.asid==asid&&e.vpn==vpn){ e.stamp=++clock_; hits_++; return e; } }
    misses_++; return std::nullopt;
  }
  void Insert(int asid,uint64_t vpn,int frame,bool writable){
    int s=vpn%sets_; int victim=0; uint64_t oldest=UINT64_MAX;
    for(int w=0;w<ways_;++w){ auto& e=e_[s*ways_+w];
      if(!e.valid){ victim=w; break; } if(e.stamp<oldest){ oldest=e.stamp; victim=w; } }
    e_[s*ways_+victim]={true,asid,vpn,frame,writable,++clock_};
  }
  void Invalidate(int asid,uint64_t vpn){
    int s=vpn%sets_;
    for(int w=0;w<ways_;++w){ auto& e=e_[s*ways_+w];
      if(e.valid&&e.asid==asid&&e.vpn==vpn) e.valid=false; }
  }
  void FlushASID(int asid){ for(auto& e:e_) if(e.asid==asid) e.valid=false; }
  uint64_t hits() const { return hits_; } uint64_t misses() const { return misses_; }
 private:
  int sets_,ways_; std::vector<TLBEntry> e_; uint64_t clock_=0,hits_=0,misses_=0;
};
enum class Replacement{ Clock, LRU, FIFO };
enum class AccessResult{ Hit, FaultLoaded, CowCopied, ProtectionFault, SegFault };
struct VMStats{ uint64_t accesses=0,faults=0,evictions=0,writebacks=0,cow_copies=0,protection_faults=0,segfaults=0; };
class VirtualMemory {
 public:
  VirtualMemory(int frames,Replacement pol=Replacement::Clock)
    :frames_(frames),pol_(pol),refcount_(frames,0),owner_asid_(frames,-1),owner_vpn_(frames,0),load_time_(frames,0){}
  void Map(AddressSpace& as,uint64_t vpn,bool writable){
    PTE* p=as.Lookup(vpn,true); p->writable=writable; p->present=false;
    if(p->swap_slot<0) p->swap_slot=next_swap_++;
  }
  // Returns frame on success.
  std::pair<AccessResult,int> Access(AddressSpace& as,uint64_t addr,bool write){
    stats_.accesses++; uint64_t vpn=addr>>12;
    if(auto t=tlb_.Lookup(as.asid(),vpn)){
      PTE* p=as.Lookup(vpn);
      if(p&&p->present&&p->frame==t->frame){
        if(write&&!p->writable&&!p->cow){ stats_.protection_faults++; return {AccessResult::ProtectionFault,-1}; }
        if(write&&p->cow) return CowFault(as,vpn,p);
        p->referenced=true; p->last_use=++tick_; if(write) p->dirty=true;
        return {AccessResult::Hit,p->frame};
      }
      tlb_.Invalidate(as.asid(),vpn); // stale
    }
    PTE* p=as.Lookup(vpn);
    if(!p){ stats_.segfaults++; return {AccessResult::SegFault,-1}; }
    if(write&&!p->writable&&!p->cow){ stats_.protection_faults++; return {AccessResult::ProtectionFault,-1}; }
    if(p->present){
      if(write&&p->cow) return CowFault(as,vpn,p);
      p->referenced=true; p->last_use=++tick_; if(write) p->dirty=true;
      tlb_.Insert(as.asid(),vpn,p->frame,p->writable);
      return {AccessResult::Hit,p->frame};
    }
    // Demand-page in (from swap / zero page).
    stats_.faults++;
    int frame=AllocateFrame(as,vpn);
    p=as.Lookup(vpn); // re-lookup: eviction may have touched other AS
    p->frame=frame; p->present=true; p->dirty=write; p->referenced=true; p->last_use=++tick_;
    refcount_[frame]=1; owner_asid_[frame]=as.asid(); owner_vpn_[frame]=vpn; load_time_[frame]=tick_;
    tlb_.Insert(as.asid(),vpn,frame,p->writable);
    return {AccessResult::FaultLoaded,frame};
  }
  // COW fork: child shares present frames read-only; write copies.
  void Fork(AddressSpace& parent,AddressSpace& child){
    parent.ForEachPTE([&](uint64_t vpn,PTE& p){
      PTE* c=child.Lookup(vpn,true); *c=p;
      if(p.present){
        refcount_[p.frame]++;
        if(p.writable){ p.cow=true; c->cow=true; }
        tlb_.Invalidate(parent.asid(),vpn);
      }
    });
  }
  void Unmap(AddressSpace& as,uint64_t vpn){
    PTE* p=as.Lookup(vpn); if(!p) return;
    if(p->present) ReleaseFrame(p->frame);
    *p=PTE{}; tlb_.Invalidate(as.asid(),vpn);
  }
  const VMStats& stats() const { return stats_; }
  const TLB& tlb() const { return tlb_; }
  int FrameRefcount(int f) const { return refcount_[f]; }
 private:
  std::pair<AccessResult,int> CowFault(AddressSpace& as,uint64_t vpn,PTE* p){
    if(refcount_[p->frame]==1){ p->cow=false; p->writable=true; p->dirty=true;
      tlb_.Insert(as.asid(),vpn,p->frame,true); return {AccessResult::Hit,p->frame}; }
    int old=p->frame; int frame=AllocateFrame(as,vpn);
    p=as.Lookup(vpn);
    ReleaseFrame(old);
    p->frame=frame; p->present=true; p->cow=false; p->writable=true; p->dirty=true;
    p->referenced=true; p->last_use=++tick_;
    refcount_[frame]=1; owner_asid_[frame]=as.asid(); owner_vpn_[frame]=vpn; load_time_[frame]=tick_;
    stats_.cow_copies++;
    tlb_.Insert(as.asid(),vpn,frame,true);
    return {AccessResult::CowCopied,frame};
  }
  void ReleaseFrame(int f){ if(--refcount_[f]==0){ owner_asid_[f]=-1; } }
  int AllocateFrame(AddressSpace& /*as*/,uint64_t /*vpn*/){
    for(int f=0;f<frames_;++f) if(refcount_[f]==0) return f;
    int victim=PickVictim();
    // Evict: mark owner PTE not-present (swap), writeback if dirty.
    // Owner AS lookup via registry.
    auto it=registry_.find(owner_asid_[victim]);
    if(it!=registry_.end()){
      if(PTE* op=it->second->Lookup(owner_vpn_[victim])){
        if(op->dirty) stats_.writebacks++;
        op->present=false; op->frame=-1; op->dirty=false; op->cow=false;
      }
    }
    tlb_.Invalidate(owner_asid_[victim],owner_vpn_[victim]);
    refcount_[victim]=0; stats_.evictions++;
    return victim;
  }
  int PickVictim(){
    // Prefer unshared frames; shared (COW) frames are pinned for replacement.
    std::vector<int> cand;
    for(int f=0;f<frames_;++f) if(refcount_[f]==1) cand.push_back(f);
    if(cand.empty()) for(int f=0;f<frames_;++f) cand.push_back(f);
    if(pol_==Replacement::FIFO)
      return *std::min_element(cand.begin(),cand.end(),[&](int a,int b){return load_time_[a]<load_time_[b];});
    if(pol_==Replacement::LRU){
      int best=cand[0]; uint64_t oldest=UINT64_MAX;
      for(int f:cand){ auto it=registry_.find(owner_asid_[f]);
        uint64_t lu=0; if(it!=registry_.end()) if(PTE* p=it->second->Lookup(owner_vpn_[f])) lu=p->last_use;
        if(lu<oldest){ oldest=lu; best=f; } }
      return best;
    }
    // Clock: second-chance sweep.
    for(int iter=0;iter<frames_*3;++iter){
      int f=hand_; hand_=(hand_+1)%frames_;
      if(refcount_[f]!=1) continue;
      auto it=registry_.find(owner_asid_[f]); PTE* p=nullptr;
      if(it!=registry_.end()) p=it->second->Lookup(owner_vpn_[f]);
      if(p&&p->referenced){ p->referenced=false; continue; }
      return f;
    }
    return cand[0];
  }
 public:
  void Register(AddressSpace& as){ registry_[as.asid()]=&as; }
 private:
  int frames_; Replacement pol_; TLB tlb_;
  std::vector<int> refcount_,owner_asid_; std::vector<uint64_t> owner_vpn_,load_time_;
  std::unordered_map<int,AddressSpace*> registry_;
  int hand_=0,next_swap_=0; uint64_t tick_=0; VMStats stats_;
};
} // namespace kernlab
