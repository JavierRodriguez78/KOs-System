#pragma once
#include <kos/user_pipe.h>

namespace kos::process {
// Lock-free policy object; callers serialize it with an IRQ-safe manager lock.
// Slot numbers are internal only. Each slot maps to an actual preallocated
// Pipe owned by the manager; no raw legacy lookup can return it.
class PipeCatalog {
    uint32_t uid_=0xffffffffu, epoch_=0;
    kos_pipe_entry_t entries_[KOS_PIPE_LIMIT]{};
public:
    void Begin(uint32_t uid) {
        for(auto& e:entries_)e={};
        if(++epoch_==0)++epoch_;
        uid_=uid;
    }
    uint32_t Epoch(uint32_t uid)const {
        return uid!=0xffffffffu&&uid==uid_?epoch_:0;
    }
    bool Active(uint32_t uid,uint32_t epoch)const {
        return epoch && epoch==Epoch(uid);
    }
    int32_t Create(uint32_t uid,uint32_t epoch,const kos_pipe_request_t& r) {
        if(!Active(uid,epoch))return KOS_SC_E_ACCESS;
        if(!kos_pipe_request_valid(KOS_PIPE_CREATE,&r))return KOS_SC_E_ARGUMENT;
        int32_t free=-1;
        for(uint32_t i=0;i<KOS_PIPE_LIMIT;++i){
            if(!entries_[i].capacity){if(free<0)free=(int32_t)i;}
            else if(kos_pipe_equal(entries_[i].name,r.name))return KOS_SC_E_EXISTS;
        }
        if(free<0)return KOS_SC_E_CAPACITY;
        entries_[free].capacity=r.capacity;
        for(uint32_t i=0;i<KOS_PIPE_NAME_BYTES;++i)entries_[free].name[i]=r.name[i];
        return free;
    }
    int32_t Remove(uint32_t uid,uint32_t epoch,const kos_pipe_request_t& r) {
        if(!Active(uid,epoch))return KOS_SC_E_ACCESS;
        if(!kos_pipe_request_valid(KOS_PIPE_REMOVE,&r))return KOS_SC_E_ARGUMENT;
        for(uint32_t i=0;i<KOS_PIPE_LIMIT;++i)
            if(entries_[i].capacity&&kos_pipe_equal(entries_[i].name,r.name)){
                entries_[i]={};return (int32_t)i;
            }
        return KOS_SC_E_NOT_FOUND;
    }
    int32_t List(uint32_t uid,uint32_t epoch,kos_pipe_snapshot_t& out)const {
        if(!Active(uid,epoch))return KOS_SC_E_ACCESS;
        out={};out.size=sizeof(out);
        for(const auto& e:entries_)if(e.capacity)out.entries[out.count++]=e;
        return KOS_SC_OK;
    }
};
}
