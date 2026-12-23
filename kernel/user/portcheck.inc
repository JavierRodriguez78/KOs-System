/* Included by the trusted bundled Ring 3 applets. */
#include <kos/user_tcp.h>
#include <kos/portcheck_service.h>
enum pc_state { PC_PENDING, PC_CHECKING, PC_OPEN, PC_CLOSED, PC_TIMEOUT, PC_DENIED, PC_ERROR, PC_DISABLED, PC_CANCELLED, PC_SKIPPED };
typedef struct { uint16_t port; unsigned char state; const char *observed; } pc_row;
enum pc_phase { PC_RUNNING, PC_COMPLETE, PC_STOPPED };
/* Everything the panel shows; the probe loop and the waits both redraw it. */
typedef struct {
    pc_row *rows; unsigned count, offset, done, current, spin, phase, panel;
    const char *ip; uint32_t start_ms, end_ms;
    char reason[80], hint[80];
} pc_view;
static const char* pc_state(unsigned s) {
    switch(s){case PC_CHECKING:return "CHECKING";case PC_OPEN:return "OPEN";case PC_CLOSED:return "CLOSED";
    case PC_TIMEOUT:return "NO REPLY";case PC_DENIED:return "DENIED";case PC_ERROR:return "NET ERROR";
    case PC_DISABLED:return "DISABLED";case PC_CANCELLED:return "CANCELLED";case PC_SKIPPED:return "SKIPPED";
    default:return "PENDING";}
}
static uint8_t pc_color(unsigned s){
    return s==PC_OPEN?0x0a:s==PC_CLOSED?0x0c:s==PC_TIMEOUT||s==PC_DENIED?0x0e:s==PC_CHECKING?0x0b:
           s==PC_SKIPPED||s==PC_PENDING?0x08:0x07;
}
static uint32_t pc_now(void){ return (uint32_t)call(KOS_SC_UPTIME,0,0,0); }
/* Bounded string building for the status lines. */
static void pc_cat(char*b,unsigned*n,const char*s){ while(*s&&*n+1<80)b[(*n)++]=*s++; b[*n]=0; }
static void pc_cat_num(char*b,unsigned*n,uint32_t v){
    char t[11];unsigned i=10;t[i]=0;do{t[--i]=(char)('0'+v%10);v/=10;}while(v);pc_cat(b,n,t+i);
}
static void pc_cat_ip(char*b,unsigned*n,uint32_t ip){
    for(int k=3;k>=0;k--){pc_cat_num(b,n,(ip>>(k*8))&255u);if(k)pc_cat(b,n,".");}
}
static void pc_cat_seconds(char*b,unsigned*n,uint32_t ms){
    pc_cat_num(b,n,ms/1000);pc_cat(b,n,".");pc_cat_num(b,n,(ms/100)%10);pc_cat(b,n," s");
}
static unsigned pc_prefix_len(uint32_t mask){ unsigned n=0; while(n<32&&(mask&(0x80000000u>>n)))n++; return n; }
static int pc_private(uint32_t ip){
    return (ip>>24)==10||(ip>>20)==0xac1u||(ip>>16)==0xc0a8u;
}
/* Explain a refused probe with what this network allows. */
static void pc_explain(pc_view*v,uint32_t ip,int disabled){
    unsigned n=0,h=0; v->reason[0]=v->hint[0]=0;
    kos_user_net_info_t net;
    int have=kos_user_net_info(&net)==0&&net.size==sizeof(net)&&(net.flags&KOS_USER_NET_IPV4);
    if(disabled){
        pc_cat(v->reason,&n,"TCP is unavailable: no trusted entropy or network.");
        pc_cat(v->hint,&h,"Use the Docker image or boot with entropy=rdseed.");
        return;
    }
    if(!have){
        pc_cat(v->reason,&n,"Denied: this machine has no IPv4 address yet.");
        pc_cat(v->hint,&h,"Wait for DHCP (see ifconfig) and try again.");
        return;
    }
    uint32_t net_base=net.ip&net.mask;
    if((ip&net.mask)!=net_base||!pc_private(ip)){
        pc_cat(v->reason,&n,"Denied: ");pc_cat_ip(v->reason,&n,ip);
        pc_cat(v->reason,&n,pc_private(ip)?" is outside this network ":" is not a private address; network ");
        pc_cat_ip(v->reason,&n,net_base);pc_cat(v->reason,&n,"/");pc_cat_num(v->reason,&n,pc_prefix_len(net.mask));
        pc_cat(v->hint,&h,"Try an address on ");pc_cat_ip(v->hint,&h,net_base);
        pc_cat(v->hint,&h,"/");pc_cat_num(v->hint,&h,pc_prefix_len(net.mask));
        if(net.gateway){pc_cat(v->hint,&h,", e.g. the gateway ");pc_cat_ip(v->hint,&h,net.gateway);}
        return;
    }
    pc_cat(v->reason,&n,"Denied: portcheck needs the root shell in the foreground.");
    pc_cat(v->hint,&h,"Log in as root and run it from the console, not in the background.");
}
static void pc_summary(const pc_view*v,char*b){
    unsigned n=0,open=0,closed=0,silent=0;
    for(unsigned i=0;i<v->done;i++){
        unsigned s=v->rows[i].state;
        open+=s==PC_OPEN;closed+=s==PC_CLOSED;silent+=s==PC_TIMEOUT;
    }
    b[0]=0;pc_cat_num(b,&n,v->done);pc_cat(b,&n,v->done==1?" port in ":" ports in ");
    pc_cat_seconds(b,&n,v->end_ms-v->start_ms);pc_cat(b,&n,": ");
    pc_cat_num(b,&n,open);pc_cat(b,&n," open, ");pc_cat_num(b,&n,closed);pc_cat(b,&n," closed, ");
    pc_cat_num(b,&n,silent);pc_cat(b,&n," no reply");
}
static void pc_draw(pc_view*v) {
    static const char spinner[]="|/-\\";
    kos_top_panel_info_t info;
    if(!v->panel||kcurses_query(&info)!=KOS_SC_OK)return;
    kcurses_begin(&console_surface,info.cols,info.rows,0x07);
    kcurses_fill(&console_surface,0,0x1f);
    unsigned x=kcurses_text(&console_surface,1,0,"KOs Portcheck | TCP ",0x1f);
    kcurses_text(&console_surface,x,0,v->ip,0x1f);
    char line[80];
    if(v->phase==PC_RUNNING){
        kcurses_text(&console_surface,1,1,"Checking selected ports - Q cancels",0x0b);
        /* [#####.....] 3/12  port 80  2.4 s  | */
        unsigned n=0,width=20,filled=v->count?v->done*width/v->count:0;
        line[0]=0;pc_cat(line,&n,"[");
        for(unsigned i=0;i<width;i++)pc_cat(line,&n,i<filled?"#":".");
        pc_cat(line,&n,"] ");pc_cat_num(line,&n,v->done<v->count?v->done+1:v->count);
        pc_cat(line,&n,"/");pc_cat_num(line,&n,v->count);
        if(v->current<v->count){pc_cat(line,&n,"  port ");pc_cat_num(line,&n,v->rows[v->current].port);}
        pc_cat(line,&n,"  ");pc_cat_seconds(line,&n,pc_now()-v->start_ms);
        x=kcurses_text(&console_surface,1,2,line,0x0b);
        kcurses_put(&console_surface,x+2,2,spinner[v->spin&3],0x0f);
    }else if(v->phase==PC_COMPLETE){
        kcurses_text(&console_surface,1,1,"Complete - Up/Down, Q exits",0x0b);
        pc_summary(v,line);kcurses_text(&console_surface,1,2,line,0x0f);
    }else{
        kcurses_text(&console_surface,1,1,"Stopped - Q exits",0x0e);
        kcurses_text(&console_surface,1,2,v->reason,0x0c);
    }
    kcurses_text(&console_surface,1,3,"PORT     STATE       EXPECTED        OBSERVED",0x0f);
    unsigned visible=info.rows>6?info.rows-6:0;
    for(unsigned i=0;i<visible&&v->offset+i<v->count;i++){
        const pc_row*r=&v->rows[v->offset+i];unsigned y=i+4;
        kcurses_number(&console_surface,1,y,r->port,0x07);
        x=kcurses_text(&console_surface,10,y,pc_state(r->state),pc_color(r->state));
        if(r->state==PC_CHECKING)kcurses_put(&console_surface,x+1,y,spinner[v->spin&3],0x0b);
        kcurses_text(&console_surface,22,y,portcheck_expected(r->port),0x07);
        kcurses_text(&console_surface,38,y,r->observed?r->observed:"-",0x07);
    }
    if(info.rows>=2){
        if(v->phase==PC_STOPPED)kcurses_text(&console_surface,1,info.rows-2,v->hint,0x07);
        else kcurses_text(&console_surface,1,info.rows-2,"Expected != verified. No reply is not closed.",0x08);
    }
    (void)kcurses_present(&console_surface);
}
static int pc_decimal(unsigned n){
    char b[11];unsigned i=10;b[i]=0;do{b[--i]=(char)('0'+n%10);n/=10;}while(n);
    return emit(b+i);
}
static void pc_text(const pc_row*r){
    pc_decimal(r->port);emit(" ");emit(pc_state(r->state));emit(" ");
    emit(portcheck_expected(r->port));emit(" ");emit(r->observed?r->observed:"-");emit("\n");
}
/* Consume exactly one reply or a bounded wait; Q cancels the owned handle.
   The panel's spinner and clock advance while waiting. */
static int pc_poll(pc_view*v,uint32_t h,kos_user_tcp_result_t*r,unsigned ticks){
    for(unsigned i=0;i<ticks;i++){
        if(ping_stopped())return KOS_SC_E_CANCELLED;
        int32_t e=kos_tcp_poll(h,r);
        if(e!=KOS_SC_E_AGAIN)return e;
        if(!ping_sleep(1))return KOS_SC_E_CANCELLED;
        if(v->panel&&i%8==7){v->spin++;pc_draw(v);}
    }
    return KOS_SC_E_TIMEOUT;
}
static int pc_port(const char* s,uint16_t*out){
    if(!s||!*s)return 0;
    unsigned n=0;
    for(;*s;s++){
        if(*s<'0'||*s>'9')return 0;
        n=n*10u+(unsigned)(*s-'0');if(n>65535)return 0;
    }
    if(!n)return 0;
    *out=(uint16_t)n;return 1;
}
static int portcheck_command(int argc,char**argv){
    const char*usage="Usage: portcheck [--text] IPV4 [PORT ...]\n"
        "One private on-link IPv4; max 16 unique TCP ports; Q cancels.\n"
        "Requires a root foreground shell and trusted entropy.\n";
    int at=1,text=0;
    uint16_t cs;
    __asm__ volatile ("mov %%cs, %0" : "=r"(cs));
    if ((cs & 3u) != 3u) return 1;
    if(argc==2&&(eq(argv[1],"-h")||eq(argv[1],"--help")))
        return emit(usage)&&emit("Execution: Ring 3 (CPL3)\n")?0:1;
    if(at<argc&&eq(argv[at],"--text")){text=1;++at;}
    uint32_t ip;
    if(at==argc||!parse_ipv4(argv[at],&ip)||argc-at-1>16){emit(usage);return 1;}
    const char*ip_text=argv[at++];
    pc_row rows[16]={0};unsigned count=0;
    static const uint16_t defaults[]={21,22,23,25,53,80,110,143,443,445,3389,8080};
    if(at==argc){count=sizeof(defaults)/sizeof(defaults[0]);for(unsigned i=0;i<count;i++)rows[i].port=defaults[i];}
    else for(;at<argc;at++){
        uint16_t p;
        if(!pc_port(argv[at],&p)){emit(usage);return 1;}
        for(unsigned j=0;j<count;j++)if(rows[j].port==p){emit("portcheck: duplicate port\n");return 1;}
        rows[count++].port=p;
    }
    kos_top_panel_info_t info;
    pc_view v={0};
    v.rows=rows;v.count=count;v.ip=ip_text;
    v.panel=!text&&kcurses_query(&info)==KOS_SC_OK&&info.rows>=8;
    unsigned visible=v.panel?info.rows-6:0,stopped=0,unavailable=0;
    v.start_ms=pc_now();
    if(!v.panel){
        emit("Checking ");pc_decimal(count);emit(count==1?" TCP port on ":" TCP ports on ");
        emit(ip_text);emit(" (Q cancels)...\nPORT STATE EXPECTED OBSERVED\n");
    }
    for(unsigned i=0;i<count;i++){
        if(ping_stopped()){stopped=1;break;}
        if(v.panel&&i>=v.offset+visible)v.offset=i-visible+1;
        v.current=i;rows[i].state=PC_CHECKING;pc_draw(&v);
        int32_t h=kos_tcp_connect_ipv4(ip,rows[i].port,1200),e=h;
        kos_user_tcp_result_t r={0};
        if(h>0){e=pc_poll(&v,(uint32_t)h,&r,160);if(!e)e=r.result;}
        if(e==KOS_SC_E_CANCELLED){rows[i].state=PC_CANCELLED;stopped=1;}
        else if(e==KOS_SC_E_CONNREFUSED)rows[i].state=PC_CLOSED;
        else if(e==KOS_SC_E_TIMEOUT)rows[i].state=PC_TIMEOUT;
        else if(e==KOS_SC_E_ACCESS){rows[i].state=PC_DENIED;unavailable=1;pc_explain(&v,ip,0);}
        else if(e==KOS_SC_E_OPERATION||e==KOS_SC_E_UNAVAILABLE){rows[i].state=PC_DISABLED;unavailable=1;pc_explain(&v,ip,1);}
        else if(e==KOS_SC_OK&&h>0){
            rows[i].state=PC_OPEN;
            int32_t re=kos_tcp_read((uint32_t)h,300,96);
            if(!re){
                re=pc_poll(&v,(uint32_t)h,&r,60);
                if(!re&&r.result>0&&r.count==(uint32_t)r.result&&r.count<=96)
                    rows[i].observed=portcheck_observed(r.bytes,r.count);
                if(re==KOS_SC_E_CANCELLED)stopped=1;
            }
        }else rows[i].state=PC_ERROR;
        if(h>0)(void)kos_tcp_cancel((uint32_t)h);
        ++v.done;v.current=i+1;
        if(v.panel)pc_draw(&v);else pc_text(&rows[i]);
        if(stopped||unavailable)break;
        /* Sequential probes with no application payload; yield between ports. */
        if(!ping_sleep(10)){stopped=1;break;}
    }
    v.end_ms=pc_now();
    if(unavailable)for(unsigned i=v.done;i<count;i++)rows[i].state=PC_SKIPPED;
    v.phase=unavailable?PC_STOPPED:PC_COMPLETE;
    if(v.panel&&!stopped){
        pc_draw(&v);
        for(;;){
            int32_t k=kcurses_key();
            if(k=='q'||k=='Q'||k==3||k=='\r'||k=='\n'||k==27)break;
            if(k==(uint8_t)KOS_KEY_UP&&v.offset)v.offset--;
            if(k==(uint8_t)KOS_KEY_DOWN&&v.offset+visible<count)v.offset++;
            if(k==(uint8_t)KOS_KEY_UP||k==(uint8_t)KOS_KEY_DOWN)pc_draw(&v);
            if(!ping_sleep(1))break;
        }
    }
    if(v.panel){for(unsigned i=0;i<v.done;i++)pc_text(&rows[i]);}
    if(unavailable){emit("portcheck: ");emit(v.reason);emit("\nportcheck: ");emit(v.hint);emit("\n");}
    else if(!stopped){char line[80];pc_summary(&v,line);emit(line);emit("\n");}
    if(stopped)emit("portcheck: cancelled\n");
    emit("Expected service is conventional; observed is passive evidence only.\n");
    return stopped||unavailable?1:0;
}
