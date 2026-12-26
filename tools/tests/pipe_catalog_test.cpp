#include <cassert>
#include <cstdio>
#include <process/pipe_catalog.hpp>
using kos::process::PipeCatalog;
static kos_pipe_request_t request(const char* name,uint32_t capacity){
    kos_pipe_request_t r{};r.size=sizeof(r);r.capacity=capacity;
    assert(kos_pipe_build_name(&r,name));return r;
}
int main(){
    PipeCatalog c;kos_pipe_snapshot_t s{};
    auto a=request("alpha",256),ab=request("alphab",8192);
    assert(c.Create(0,0,a)==KOS_SC_E_ACCESS);
    c.Begin(0);auto root=c.Epoch(0);assert(root&&c.Epoch(1001)==0);
    assert(c.Create(0,root,a)==0);
    assert(c.Create(0,root,ab)==1); // exact names, not prefixes
    assert(c.Create(0,root,a)==KOS_SC_E_EXISTS);
    assert(c.List(0,root,s)==0&&s.count==2&&s.entries[0].capacity==256);
    assert(c.List(1001,root,s)==KOS_SC_E_ACCESS);
    auto rm=request("alpha",0);
    assert(c.Remove(1001,root,rm)==KOS_SC_E_ACCESS);
    assert(c.Remove(0,root,rm)==0);
    assert(c.Remove(0,root,rm)==KOS_SC_E_NOT_FOUND);
    for(unsigned i=0;i<10000;++i){assert(c.Create(0,root,a)==0);assert(c.Remove(0,root,rm)==0);}
    auto bad=a;bad.name[8]='x';assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    bad=a;bad.capacity=8193;assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    bad=a;bad.size--;assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    assert(!kos_pipe_build_name(&bad,"shell-input"));
    assert(!kos_pipe_build_name(&bad,"bad/name"));
    assert(!kos_pipe_build_name(&bad,"12345678901234567890123456789012"));
    uint32_t cap=0;assert(kos_pipe_parse_capacity("8192",&cap)&&cap==8192);
    assert(!kos_pipe_parse_capacity("429496729600",&cap)&&!kos_pipe_parse_capacity("0",&cap));
    for(unsigned i=0;i<7;++i){char n[3]={'p',char('0'+i),0};assert(c.Create(0,root,request(n,8192))>=0);}
    assert(c.Create(0,root,a)==KOS_SC_E_CAPACITY);
    assert(c.List(0,root,s)==0&&s.count==8);
    c.Begin(1001);auto user=c.Epoch(1001);assert(user&&user!=root);
    assert(c.List(0,root,s)==KOS_SC_E_ACCESS);
    assert(c.Remove(1001,root,rm)==KOS_SC_E_ACCESS);
    assert(c.List(1001,user,s)==0&&s.count==0);
    for(const auto& e:s.entries)assert(e.capacity==0&&e.name[0]==0);
    assert(c.Create(1001,user,a)==0);
    c.Begin(1001);assert(c.Epoch(1001)!=user);
    assert(c.Remove(1001,user,rm)==KOS_SC_E_ACCESS);
    assert(c.List(1001,c.Epoch(1001),s)==0&&s.count==0);
    c.Begin(0xffffffffu);assert(!c.Epoch(1001));
    std::puts("Pipe catalog: strict names, bounded quota, ownership, stale sessions and 10000 slot reuses PASS");
}
