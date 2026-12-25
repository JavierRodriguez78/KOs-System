#include <process/cpu_admin_control.hpp>
#include <process/cpu_adaptive_service.hpp>
#include <process/cpu_experience_service.hpp>
#include <process/cpu_learn_service.hpp>
#include <process/cpu_quota_control.hpp>
#include <process/cpu_model_runner.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <memory/heap.hpp>
#include <lib/stdio.hpp>
#include <console/logger.hpp>
#include <kos/user_syscall.h>
#include <lib/string.hpp>

namespace kos::process {
int32_t FormatCpuAdmin(const kos_cpu_admin_request_t& req,const adaptive::Record& record,
                       bool has_record,uint32_t index,bool show_path,char* line) {
    namespace q=quota;
    namespace ad=adaptive;
    namespace fm=adaptive::filemodel;
    const unsigned size=KOS_CPU_ADMIN_LINE;
    const char* result="status";
    if (req.op<CPU_ADAPT_STATUS) {
        if(req.op==CPU_QUOTA_INVALID)result="invalid";
        else if(req.op==CPU_QUOTA_OFF) {
            ad::SetCharge(ad::Charge::Nobody);
            q::SetEnabled(false);result="off";
        } else if(kos_cpu_admin_mutates(req.op)&&ad::Get().charge!=ad::Charge::Nobody)result="refused";
        else if(req.op==CPU_QUOTA_ON){q::SetEnabled(true);result="on";}
        else if(req.op==CPU_QUOTA_SWEEP)result=q::StartSweep(req.seconds)?"sweep":"refused";
        else if(req.op==CPU_QUOTA_DELTA)result=q::ResultName(q::Request(req.delta,req.seconds*1000u));
        auto st=q::Get();
        kos::sys::snprintf(line,size,"cpuquota: result=%s enabled=%u quota_pct=%u.%u lease_ms=%u expired=%u accepted=%u rejected=%u",
            result,(uint32_t)st.enabled,st.quota/10,st.quota%10,st.lease_ms_left,st.expirations,st.accepted,st.rejected);
    } else if(req.op==CPU_ADAPT_LOG) {
        if(!has_record) {
            if(index)return 0;
            kos::sys::snprintf(line,size,"cpuadapt: nothing recorded (cpuadapt on)");
        } else {
            kos::sys::snprintf(line,size,"cpuadapt-log: ");
            ad::Format(record,line+14,size-14);
        }
    } else {
        switch(req.op) {
            case CPU_ADAPT_INVALID:result="invalid";break;
            case CPU_ADAPT_ON:result=ad::Start()?"on":"failed";break;
            case CPU_ADAPT_OFF:ad::Stop();result="off";break;
            case CPU_ADAPT_OBSERVE:ad::SetCharge(ad::Charge::Nobody);result="observe";break;
            case CPU_ADAPT_RULE:result=ad::SetCharge(ad::Charge::Rule)?"active":"refused";break;
            case CPU_ADAPT_LEARN:result=ad::SetCharge(ad::Charge::Rule,true)?"learn":"refused";break;
            case CPU_ADAPT_TRAIN:kos::process::learn::TrainNow();result="train";break;
            case CPU_ADAPT_TRAIN_STOP:kos::process::learn::StopRun();result="train-stop";break;
            case CPU_ADAPT_MODEL:   // #478: the learned weights, without waiting for the evaluation
                result=ad::HandOver()?"active":"refused";
                if(result[0]=='a')kos::console::Logger::Log("CPU adaptive control: the model takes the quota (asked)");
                break;
            case CPU_ADAPT_SHADOW:kos::process::learn::EvaluateNow();result="shadow";break;
            case CPU_ADAPT_NONE:ad::UseModel(ad::ModelSource::None);result="model";break;
            case CPU_ADAPT_TEST:ad::UseModel(ad::ModelSource::Test);result="model";break;
            case CPU_ADAPT_BAD:ad::UseModel(ad::ModelSource::Bad);result="model";break;
            case CPU_ADAPT_PREVIOUS:kos::process::learn::RollBack();result="previous";break;
            case CPU_ADAPT_FILE:ad::UseModelFile(req.path);result="model";break;
            case CPU_ADAPT_AUTO:fm::SetMode(ad::RunMode::Auto);result="run";break;
            case CPU_ADAPT_CPU:fm::SetMode(ad::RunMode::Cpu);result="run";break;
            case CPU_ADAPT_GPU:fm::SetMode(ad::RunMode::Gpu);result="run";break;
            case CPU_ADAPT_FAULT:fm::InjectFault();result="fault";break;
            default:break;
        }
        kos::sys::snprintf(line,size,"cpuadapt: result=%s ",result);
        unsigned k=kos::lib::String::strlen((const int8_t*)line);
        ad::Format(ad::Get(),line+k,size-k);
        k=kos::lib::String::strlen((const int8_t*)line);
        if(k+2<size) {
            line[k++]=' ';
            fm::Info info;fm::Get(info);if(!show_path)info.path[0]=0;fm::Format(info,line+k,size-k);
        }
        k=kos::lib::String::strlen((const int8_t*)line);
        if(k+100<size) {
            namespace vgd=kos::drivers::gpu::virtio_gpu;
            auto res=vgd::VirtioGpuDriver::ResourceStats();
            kos::sys::snprintf(line+k,size-k," heap_kib=%u gpu_resources=%u gpu_resource_kib=%u gpu_device_kib=%u",
                kos::memory::Heap::Used()/1024,res.resources,res.bytes/1024,res.device_bytes/1024);
        }
        k=kos::lib::String::strlen((const int8_t*)line);
        if(k+2<size) {
            line[k++]=' ';
            kos::process::experience::Format(kos::process::experience::Get(),line+k,size-k);
        }
        k=kos::lib::String::strlen((const int8_t*)line);
        if(k+2<size) {
            line[k++]=' ';
            kos::process::learn::Format(kos::process::learn::Get(),line+k,size-k);
        }
    }
    unsigned n=kos::lib::String::strlen((const int8_t*)line);
    if(n+2>size)return KOS_SC_E_CAPACITY;
    line[n++]='\n';line[n]=0;
    return n;
}
}
