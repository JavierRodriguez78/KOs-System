#include <cassert>
#include <cstdio>
#include <process/mqueue_catalog.hpp>
using kos::process::MqueueCatalog;
static kos_mq_request_t request(const char* name,uint32_t n,uint32_t bytes){
    kos_mq_request_t r{};r.size=sizeof(r);r.max_messages=n;r.max_message_bytes=bytes;
    assert(kos_mq_build_name(&r,name));return r;
}
int main(){
    MqueueCatalog c;kos_mq_snapshot_t s{};
    auto a=request("alpha",64,256),ab=request("alphab",8,128),rm=request("alpha",0,0);
    assert(c.Create(0,0,a)==KOS_SC_E_ACCESS);
    c.Begin(0);auto root=c.Epoch(0);assert(root&&c.Epoch(1001)==0);
    assert(c.Create(0,root,a)==0);
    assert(c.Create(0,root,ab)==1);
    assert(c.Create(0,root,a)==KOS_SC_E_EXISTS);
    assert(c.List(0,root,s)==0&&s.count==2&&s.entries[0].max_messages==64&&s.entries[0].max_message_bytes==256&&s.entries[0].message_count==0&&s.reserved_bytes==17408);
    assert(c.List(1001,root,s)==KOS_SC_E_ACCESS);
    assert(c.Remove(1001,root,rm)==KOS_SC_E_ACCESS);
    assert(c.Remove(0,root,rm)==0);
    assert(c.Remove(0,root,rm)==KOS_SC_E_NOT_FOUND);
    for(unsigned i=0;i<10000;++i){assert(c.Create(0,root,a)==0);assert(c.Remove(0,root,rm)==0);}
    assert(c.List(0,root,s)==0&&s.reserved_bytes==1024);
    auto bad=a;bad.name[8]='x';assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    bad=a;bad.max_message_bytes=1025;assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    bad=a;bad.max_messages=65;assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    bad=a;bad.max_message_bytes=1024;assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    bad=a;bad.max_messages=0;assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    bad=a;bad.size--;assert(c.Create(0,root,bad)==KOS_SC_E_ARGUMENT);
    bad=rm;bad.max_message_bytes=1;assert(c.Remove(0,root,bad)==KOS_SC_E_ARGUMENT);
    assert(!kos_mq_build_name(&bad,"bad/name"));
    assert(!kos_mq_build_name(&bad,"12345678901234567890123456789012"));
    uint32_t cap=0;assert(kos_mq_parse("1024",1024,&cap)&&cap==1024);
    assert(!kos_mq_parse("429496729600",1024,&cap)&&!kos_mq_parse("0",64,&cap));
    assert(!kos_mq_parse("12x",64,&cap)&&!kos_mq_parse("65",64,&cap));
    assert(c.Remove(0,root,request("alphab",0,0))==1);
    for(unsigned i=0;i<4;++i){char n[3]={'q',char('0'+i),0};assert(c.Create(0,root,request(n,64,256))>=0);}
    assert(c.List(0,root,s)==0&&s.count==4&&s.reserved_bytes==65536);
    assert(c.Create(0,root,a)==KOS_SC_E_CAPACITY);
    assert(c.Remove(0,root,request("q0",0,0))==0);
    assert(c.Create(0,root,request("fresh",1,1))==0);
    c.Begin(0);root=c.Epoch(0);
    for(unsigned i=0;i<8;++i){char n[3]={'q',char('0'+i),0};assert(c.Create(0,root,request(n,1,1))>=0);}
    assert(c.Create(0,root,a)==KOS_SC_E_CAPACITY);
    c.Begin(1001);auto user=c.Epoch(1001);assert(user&&user!=root);
    assert(c.List(0,root,s)==KOS_SC_E_ACCESS);
    assert(c.Remove(1001,root,rm)==KOS_SC_E_ACCESS);
    assert(c.List(1001,user,s)==0&&s.count==0&&s.reserved_bytes==0);
    for(const auto& e:s.entries)assert(e.max_messages==0&&e.max_message_bytes==0&&e.message_count==0&&e.name[0]==0);
    assert(c.Create(1001,user,a)==0);
    c.Begin(1001);assert(c.Epoch(1001)!=user);
    assert(c.Remove(1001,user,rm)==KOS_SC_E_ACCESS);
    assert(c.List(1001,c.Epoch(1001),s)==0&&s.count==0&&s.reserved_bytes==0);
    c.Begin(0xffffffffu);assert(!c.Epoch(1001));
    uint32_t pid=0;
    assert(kos_mq_parse_pid("0",&pid)&&pid==0);
    assert(kos_mq_parse_pid("0x80000042",&pid)&&pid==0x80000042u);
    assert(kos_mq_parse_pid("2147483714",&pid)&&pid==0x80000042u);
    assert(!kos_mq_parse_pid("0x80000000",&pid)&&!kos_mq_parse_pid("42",&pid));
    assert(!kos_mq_parse_pid("4294967296",&pid)&&!kos_mq_parse_pid("0x100000000",&pid));
    kos_mq_send_t send{};send.size=sizeof(send);send.bytes=4;
    send.name[0]='q';assert(kos_mq_send_valid(&send));
    send.receiver_pid=42;assert(!kos_mq_send_valid(&send));
    send.receiver_pid=0x80000042u;assert(kos_mq_send_valid(&send));
    send.bytes=1025;assert(!kos_mq_send_valid(&send));
    kos_mq_receive_t recv{};recv.size=sizeof(recv);recv.capacity=1024;recv.name[0]='q';
    assert(kos_mq_receive_valid(&recv));recv.sender_pid=1;assert(!kos_mq_receive_valid(&recv));
    std::puts("Queue catalog: strict names, count/byte quotas, ownership, stale sessions and 10000 slot reuses PASS");
}
