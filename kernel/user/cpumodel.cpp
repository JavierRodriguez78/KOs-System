#include <kos/cpustat_format.h>
#include <process/cpu_model_check.hpp>
#include <process/cpu_model_file_check.hpp>
#include "cpumodel_file_retry.hpp"

namespace cm = kos::process::cpumodel;
namespace tm = kos::process::telemetry;

// Only private, bounded memory, reclaimed with the Ring 3 address space.
// Reuse the same reference implementation and format limits as the kernel.
static float storage[2 * cm::kInputs + cm::kMaxParams + 2 * cm::kMaxWidth];
static_assert(sizeof(storage) < KOS_USER_MEMORY_MAX / 2, "model memory budget");

extern "C" void* memset(void* dst, int c, unsigned n) {
    auto* p = static_cast<unsigned char*>(dst);
    for (unsigned i=0;i<n;++i) p[i]=static_cast<unsigned char>(c);
    return dst;
}
extern "C" void* memcpy(void* dst, const void* src, unsigned n) {
    auto* p=static_cast<unsigned char*>(dst);
    const auto* q=static_cast<const unsigned char*>(src);
    for(unsigned i=0;i<n;++i)p[i]=q[i];
    return dst;
}
static int32_t call(uint32_t op,uint32_t a=0,uint32_t b=0,uint32_t c=0) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,b,c);
}
static int32_t read_only(cpumodel_io::RetryBudget& budget,uint32_t op,uint32_t a,uint32_t b,uint32_t c=0) {
    return cpumodel_io::ReadOnlyCall(budget,op,a,b,c,
        [](uint32_t operation,uint32_t x,uint32_t y,uint32_t z){return call(operation,x,y,z);},
        [](){return call(KOS_SC_SLEEP_TICKS,1);});
}
static int emit(const char* p,unsigned n,void*) {
    while(n) {
        unsigned size=n>KOS_SC_MAX_WRITE?KOS_SC_MAX_WRITE:n;
        unsigned tries=0;
        for(;;) {
            int32_t r=call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,(uint32_t)p,size);
            if(r==(int32_t)size)break;
            if(r!=KOS_SC_E_AGAIN||++tries>200||call(KOS_SC_SLEEP_TICKS,1)!=KOS_SC_OK)return 0;
        }
        p+=size;n-=size;
    }
    return 1;
}
static bool eq(const char* a,const char* b) {
    while(*a&&*a==*b){++a;++b;} return *a==*b;
}
static int say(const char* text,int code) {
    kos_cpu_line_t l={{0},0,1};cpu_cat(&l,text);
    return cpu_flush(&l,emit,nullptr)?code:2;
}
static bool sampled(float f[cm::kInputs]) {
    kos_cpu_sample_t p{};
    if(kos_user_cpu_sample(&p,0)!=KOS_SC_OK||p.size!=sizeof(p)||
       p.version!=KOS_CPU_SAMPLE_VERSION||p.complete!=1)return false;
    tm::Sample s{};
    s.complete=p.complete;s.cpus=p.cpus;s.cpu_permille=p.cpu_permille;s.ready_tasks=p.ready_tasks;
    s.frame_us=p.frame_us;s.ram_free_kib=p.ram_free_kib;s.ram_total_kib=p.ram_total_kib;
    s.background_permille=p.background_permille;s.quota_permille=p.quota_permille;
    return cm::Features(s,f)==cm::Status::Ok;
}
static void report(kos_cpu_line_t& l,uint32_t checks,uint32_t failed,uint32_t first,
                   uint32_t vectors,uint32_t actions,uint32_t error) {
    cpu_field(&l," checks=",checks);cpu_field(&l," failed=",failed);
    cpu_field(&l," first_line=",first);cpu_field(&l," vectors=",vectors);
    cpu_field(&l," actions=",actions);cpu_field(&l," max_err_e9=",error);
}
static int selfcheck() {
    cm::FileCheckReport fr{};
    cm::FileSelfCheck(fr,storage,cm::kFileCheckFloats);
    kos_cpu_line_t l={{0},0,1};cpu_cat(&l,"cpumodel: files");
    report(l,fr.checks,fr.failed,fr.first_failed_line,fr.vectors,fr.actions_matched,fr.max_error_e9);
    cpu_field(&l," large_params=",fr.large_params);cpu_field(&l," reads=",fr.large_reads);
    cpu_cat(&l,fr.failed?" FAIL":" PASS");
    if(!cpu_flush(&l,emit,nullptr))return 2;
    cm::CheckReport r{};cm::SelfCheck(r);
    l.n=0;l.ok=1;cpu_cat(&l,"cpumodel: test");
    report(l,r.checks,r.failed,r.first_failed_line,r.vectors,r.actions_matched,r.max_error_e9);
    cpu_cat(&l,r.failed?" FAIL":" PASS");
    return cpu_flush(&l,emit,nullptr)?(fr.failed||r.failed?1:0):2;
}
struct DiskModel {
    int32_t fd;
    uint32_t size;
    cpumodel_io::RetryBudget* budget;
    uint32_t base=0, filled=0;
    uint8_t bytes[KOS_SC_READ_AT_BYTES];
};
static int32_t read_model(void* ctx,uint32_t offset,uint8_t* out,uint32_t len) {
    auto& d=*static_cast<DiskModel*>(ctx);
    if(len>KOS_SC_READ_AT_BYTES||offset+len<offset||offset>d.size)return -1;
    if(len>d.size-offset)len=d.size-offset;
    uint32_t done=0;
    while(done<len) {
        const uint32_t at=offset+done;
        if(!d.filled||at<d.base||at-d.base>=d.filled) {
            d.filled=0;
            uint32_t n=d.size-at;
            if(n>KOS_SC_READ_AT_BYTES)n=KOS_SC_READ_AT_BYTES;
            kos_user_read_at_t req{at,(uint32_t)d.bytes,n,0};
            const int32_t rc=read_only(*d.budget,KOS_SC_FILE_READ_AT,d.fd,(uint32_t)&req,sizeof(req));
            if(rc!=(int32_t)n||req.file_size!=d.size)return -1;
            d.base=at;d.filled=n;
        }
        uint32_t n=d.filled-(at-d.base);
        if(n>len-done)n=len-done;
        memcpy(out+done,d.bytes+at-d.base,n);done+=n;
    }
    return done;
}
static int file(const char* path) {
    unsigned n=0;
    for(;n<128&&path[n];++n)if((unsigned char)path[n]<32||path[n]==127)return say("cpumodel: invalid path",1);
    if(path[0]!='/'||n==128)return say("cpumodel: file needs an absolute path, as /models/net.mdl",1);
    cpumodel_io::RetryBudget budget{};
    int32_t fd=read_only(budget,KOS_SC_FILE_OPEN,(uint32_t)path,KOS_SC_OPEN_READ);
    kos_user_read_at_t req{0,0,0,0};
    cm::Status st=cm::Status::ReadError;
    cm::FileHeader h{};cm::Net net{};
    if(fd>=0&&read_only(budget,KOS_SC_FILE_READ_AT,fd,(uint32_t)&req,sizeof(req))==0) {
        DiskModel disk{};disk.fd=fd;disk.size=req.file_size;disk.budget=&budget;
        cm::Source src{&disk,read_model,req.file_size};
        st=cm::ReadHeader(src,h);
        if(st==cm::Status::Ok) {
            if(h.StorageFloats()+h.ScratchFloats()>sizeof(storage)/sizeof(float))st=cm::Status::TooLarge;
            else st=cm::LoadNet(src,storage,h.StorageFloats(),net);
        }
    }
    if(fd>=0&&call(KOS_SC_FILE_CLOSE,fd)!=0)st=cm::Status::ReadError;
    kos_cpu_line_t l={{0},0,1};cpu_cat(&l,"cpumodel: file ");cpu_cat(&l,path);
    cpu_cat(&l," status=");cpu_cat(&l,cm::StatusName(st));
    int result=1;
    if(st==cm::Status::Ok) {
        cpu_cat(&l," shape=");
        for(uint32_t i=0;i<=h.layers;++i){if(i)cpu_cat(&l,"-");cpu_num(&l,h.widths[i]);}
        cpu_field(&l," params=",h.params);cpu_field(&l," bytes=",req.file_size);
        cpu_field(&l," model=",h.model_version);cpu_field(&l," trained=",h.trained);
        float f[cm::kInputs];
        const bool ok=sampled(f);
        if(!ok)for(uint32_t i=0;i<cm::kInputs;++i)f[i]=net.Mean()[i];
        const auto d=cm::InferNet(net,f,storage+h.StorageFloats(),h.ScratchFloats());
        cpu_cat(&l,ok?" input=sample":" input=mean");
        cpu_cat(&l," result=");cpu_cat(&l,cm::StatusName(d.status));
        cpu_cat(&l," change_pp=");
        if(d.delta_pp<0)cpu_cat(&l,"-");
        cpu_num(&l,(uint32_t)(d.delta_pp<0?-d.delta_pp:d.delta_pp));
        result=d.status==cm::Status::Ok?0:1;
    } else cpu_field(&l," bytes=",req.file_size);
    return cpu_flush(&l,emit,nullptr)?result:2;
}
extern "C" int main(int argc,char** argv) {
    uint16_t cs;__asm__ volatile ("movw %%cs, %0":"=r"(cs));
    if((cs&3)!=3)return 2;
    if(argc==2&&eq(argv[1],"test"))return selfcheck();
    if(argc==3&&eq(argv[1],"file"))return file(argv[2]);
    if(argc!=1)return say("Usage: cpumodel [test|file ABSOLUTE_PATH]",1);
    float f[cm::kInputs];kos_cpu_line_t l={{0},0,1};
    cpu_field(&l,"cpumodel: 6-8-5, ",cm::kParams);cpu_field(&l," parameters, format ",cm::kFormatVersion);
    cpu_field(&l,", features ",cm::kFeatureVersion);
    cpu_cat(&l,". No trained weights loaded (#81): no change proposed. Last sample: ");
    cpu_cat(&l,sampled(f)?"usable":"not usable (incomplete window)");
    return cpu_flush(&l,emit,nullptr)?0:2;
}
