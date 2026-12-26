#pragma once
#include <kos/user_mqueue.h>
namespace kos::process {
// Callers serialize all operations with the manager's IRQ-safe lock. Entries
// map to actual MessageQueue slots unreachable through the raw kernel API.
class MqueueCatalog {
    uint32_t uid_=0xffffffffu, epoch_=0, reserved_=0;
    kos_mq_entry_t entries_[KOS_MQ_LIMIT]{};
public:
    void Begin(uint32_t uid) {
        for(auto& e:entries_)e={};
        reserved_=0;
        if(++epoch_==0)++epoch_;
        uid_=uid;
    }
    uint32_t Epoch(uint32_t uid)const {
        return uid!=0xffffffffu&&uid==uid_?epoch_:0;
    }
    bool Active(uint32_t uid,uint32_t epoch)const {
        return epoch && epoch==Epoch(uid);
    }
    int32_t Find(uint32_t uid,uint32_t epoch,const char* name)const {
        if(!Active(uid,epoch))return KOS_SC_E_ACCESS;
        if(!kos_mq_name_valid(name))return KOS_SC_E_ARGUMENT;
        for(uint32_t i=0;i<KOS_MQ_LIMIT;++i)
            if(entries_[i].max_messages&&kos_mq_equal(entries_[i].name,name))return (int32_t)i;
        return KOS_SC_E_NOT_FOUND;
    }
    int32_t Create(uint32_t uid,uint32_t epoch,const kos_mq_request_t& r) {
        if(!Active(uid,epoch))return KOS_SC_E_ACCESS;
        if(!kos_mq_request_valid(KOS_MQ_CREATE,&r))return KOS_SC_E_ARGUMENT;
        int32_t free=-1;
        for(uint32_t i=0;i<KOS_MQ_LIMIT;++i){
            if(!entries_[i].max_messages){if(free<0)free=(int32_t)i;}
            else if(kos_mq_equal(entries_[i].name,r.name))return KOS_SC_E_EXISTS;
        }
        const uint32_t bytes=r.max_messages*r.max_message_bytes;
        if(free<0 || bytes>KOS_MQ_MAX_SESSION_BYTES-reserved_)return KOS_SC_E_CAPACITY;
        entries_[free].max_messages=r.max_messages;
        entries_[free].max_message_bytes=r.max_message_bytes;
        for(uint32_t i=0;i<KOS_MQ_NAME_BYTES;++i)entries_[free].name[i]=r.name[i];
        reserved_+=bytes;
        return free;
    }
    int32_t Remove(uint32_t uid,uint32_t epoch,const kos_mq_request_t& r) {
        if(!Active(uid,epoch))return KOS_SC_E_ACCESS;
        if(!kos_mq_request_valid(KOS_MQ_REMOVE,&r))return KOS_SC_E_ARGUMENT;
        for(uint32_t i=0;i<KOS_MQ_LIMIT;++i)
            if(entries_[i].max_messages&&kos_mq_equal(entries_[i].name,r.name)){
                reserved_-=entries_[i].max_messages*entries_[i].max_message_bytes;
                entries_[i]={};return (int32_t)i;
            }
        return KOS_SC_E_NOT_FOUND;
    }
    int32_t List(uint32_t uid,uint32_t epoch,kos_mq_snapshot_t& out)const {
        if(!Active(uid,epoch))return KOS_SC_E_ACCESS;
        out={};out.size=sizeof(out);out.reserved_bytes=reserved_;out.max_bytes=KOS_MQ_MAX_SESSION_BYTES;
        for(const auto& e:entries_)if(e.max_messages)out.entries[out.count++]=e;
        return KOS_SC_OK;
    }
};
}
