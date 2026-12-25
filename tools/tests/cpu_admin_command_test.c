#include <kos/cpu_admin_command.h>
#include <assert.h>
#include <stdio.h>
#define CHECK(adapt,expected,...) do{const char* args[]={__VA_ARGS__};assert(kos_cpu_admin_parse(adapt,sizeof(args)/sizeof(*args),args,&r)==(expected));}while(0)
int main(void){
    kos_cpu_admin_request_t r;
    CHECK(0,CPU_QUOTA_STATUS,"cpuquota");
    CHECK(0,CPU_QUOTA_ON,"cpuquota","on");
    CHECK(0,CPU_QUOTA_OFF,"cpuquota","off");
    CHECK(0,CPU_QUOTA_DELTA,"cpuquota","-10","1");assert(r.delta==-10&&r.seconds==1);
    CHECK(0,CPU_QUOTA_DELTA,"cpuquota","+5");assert(r.delta==5&&r.seconds==10);
    CHECK(0,CPU_QUOTA_INVALID,"cpuquota","-7");
    CHECK(0,CPU_QUOTA_INVALID,"cpuquota","-10","999999999999999");
    CHECK(0,CPU_QUOTA_INVALID,"cpuquota","-10","0");
    CHECK(0,CPU_QUOTA_INVALID,"cpuquota","on","extra");
    CHECK(0,CPU_QUOTA_INVALID,"cpuquota","sweep","4294967296");
    CHECK(0,CPU_QUOTA_INVALID,"cpuquota","sweep","5");
    CHECK(0,CPU_QUOTA_SWEEP,"cpuquota","sweep","6");
    CHECK(1,CPU_ADAPT_STATUS,"cpuadapt");
    CHECK(1,CPU_ADAPT_LOG,"cpuadapt","log","99");assert(r.seconds==64);
    CHECK(1,CPU_ADAPT_INVALID,"cpuadapt","log","5","extra");
    CHECK(1,CPU_ADAPT_RULE,"cpuadapt","active","rule");
    CHECK(1,CPU_ADAPT_MODEL,"cpuadapt","active","model");
    CHECK(1,CPU_ADAPT_FILE,"cpuadapt","model","file","/model.mdl");
    CHECK(1,CPU_ADAPT_INVALID,"cpuadapt","model","file","model.mdl");
    CHECK(1,CPU_ADAPT_INVALID,"cpuadapt","fault","gpu","extra");
    CHECK(1,CPU_ADAPT_GPU,"cpuadapt","run","gpu");
    CHECK(1,CPU_ADAPT_OBSERVE,"cpuadapt","observe");
    CHECK(1,CPU_ADAPT_LEARN,"cpuadapt","learn");
    CHECK(1,CPU_ADAPT_INVALID,"cpuadapt","learn","extra");
    CHECK(1,CPU_ADAPT_TRAIN,"cpuadapt","train");
    CHECK(1,CPU_ADAPT_TRAIN_STOP,"cpuadapt","train","stop");
    CHECK(1,CPU_ADAPT_INVALID,"cpuadapt","train","now");
    assert(kos_cpu_admin_mutates(CPU_ADAPT_LEARN)&&kos_cpu_admin_mutates(CPU_ADAPT_TRAIN)&&CPU_ADMIN_LAST==CPU_ADAPT_SHADOW);
    CHECK(1,CPU_ADAPT_SHADOW,"cpuadapt","shadow");
    assert(kos_cpu_admin_mutates(CPU_ADAPT_SHADOW));
    CHECK(1,CPU_ADAPT_PREVIOUS,"cpuadapt","model","previous");
    assert(kos_cpu_admin_mutates(CPU_ADAPT_PREVIOUS));
    assert(!kos_cpu_admin_mutates(CPU_ADAPT_LOG)&&!kos_cpu_admin_mutates(CPU_QUOTA_INVALID));
    assert(kos_cpu_admin_mutates(CPU_ADAPT_FILE)&&kos_cpu_admin_mutates(CPU_QUOTA_DELTA));
    puts("CPU admin grammar and grant classification PASS");
}
