/* Included by the trusted bundled Ring 3 applets. */
#include <kos/user_tcp.h>
#include <kos/portcheck_service.h>
enum pc_state { PC_PENDING, PC_CHECKING, PC_OPEN, PC_CLOSED, PC_TIMEOUT, PC_DENIED, PC_ERROR, PC_DISABLED, PC_CANCELLED };
typedef struct { uint16_t port; unsigned char state; const char *observed; } pc_row;
static const char* pc_state(unsigned s) {
    switch(s){case PC_CHECKING:return "CHECKING";case PC_OPEN:return "OPEN";case PC_CLOSED:return "CLOSED";
    case PC_TIMEOUT:return "NO REPLY";case PC_DENIED:return "DENIED";case PC_ERROR:return "NET ERROR";
    case PC_DISABLED:return "DISABLED";case PC_CANCELLED:return "CANCELLED";default:return "PENDING";}
}
static uint8_t pc_color(unsigned s){
    return s==PC_OPEN?0x0a:s==PC_CLOSED?0x0c:s==PC_TIMEOUT||s==PC_DENIED?0x0e:s==PC_CHECKING?0x0b:0x07;
}
static void pc_draw(const pc_row* rows,unsigned n,unsigned offset,const char* ip,int complete) {
    kos_top_panel_info_t info;
    if(kcurses_query(&info)!=KOS_SC_OK)return;
    kcurses_begin(&console_surface,info.cols,info.rows,0x07);
    kcurses_fill(&console_surface,0,0x1f);
    unsigned x=kcurses_text(&console_surface,1,0,"KOs Portcheck | TCP ",0x1f);
    kcurses_text(&console_surface,x,0,ip,0x1f);
    kcurses_text(&console_surface,1,1,complete?"Complete - Up/Down, Q exits":"Checking selected ports - Q cancels",0x0b);
    kcurses_text(&console_surface,1,3,"PORT     STATE       EXPECTED        OBSERVED",0x0f);
    unsigned visible=info.rows>6?info.rows-6:0;
    for(unsigned i=0;i<visible&&offset+i<n;i++){
        const pc_row*r=&rows[offset+i];unsigned y=i+4;
        kcurses_number(&console_surface,1,y,r->port,0x07);
        kcurses_text(&console_surface,10,y,pc_state(r->state),pc_color(r->state));
        kcurses_text(&console_surface,22,y,portcheck_expected(r->port),0x07);
        kcurses_text(&console_surface,38,y,r->observed?r->observed:"-",0x07);
    }
    if(info.rows>=2)kcurses_text(&console_surface,1,info.rows-2,"Expected != verified. No reply is not closed.",0x08);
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
/* Consume exactly one reply or a bounded wait; Q cancels the owned handle. */
static int pc_poll(uint32_t h,kos_user_tcp_result_t*r,unsigned ticks){
    for(unsigned i=0;i<ticks;i++){
        if(ping_stopped())return KOS_SC_E_CANCELLED;
        int32_t e=kos_tcp_poll(h,r);
        if(e!=KOS_SC_E_AGAIN)return e;
        if(!ping_sleep(1))return KOS_SC_E_CANCELLED;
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
    int panel=!text&&kcurses_query(&info)==KOS_SC_OK&&info.rows>=8;
    unsigned offset=0,visible=panel?info.rows-6:0,finished=0,stopped=0,unavailable=0;
    if(!panel){emit("PORT STATE EXPECTED OBSERVED\n");}
    for(unsigned i=0;i<count;i++){
        if(ping_stopped()){stopped=1;break;}
        if(panel&&i>=offset+visible)offset=i-visible+1;
        rows[i].state=PC_CHECKING;if(panel)pc_draw(rows,count,offset,ip_text,0);
        int32_t h=kos_tcp_connect_ipv4(ip,rows[i].port,1200),e=h;
        kos_user_tcp_result_t r={0};
        if(h>0){e=pc_poll((uint32_t)h,&r,160);if(!e)e=r.result;}
        if(e==KOS_SC_E_CANCELLED){rows[i].state=PC_CANCELLED;stopped=1;}
        else if(e==KOS_SC_E_CONNREFUSED)rows[i].state=PC_CLOSED;
        else if(e==KOS_SC_E_TIMEOUT)rows[i].state=PC_TIMEOUT;
        else if(e==KOS_SC_E_ACCESS){rows[i].state=PC_DENIED;unavailable=1;}
        else if(e==KOS_SC_E_OPERATION||e==KOS_SC_E_UNAVAILABLE){rows[i].state=PC_DISABLED;unavailable=1;}
        else if(e==KOS_SC_OK&&h>0){
            rows[i].state=PC_OPEN;
            int32_t re=kos_tcp_read((uint32_t)h,300,96);
            if(!re){
                re=pc_poll((uint32_t)h,&r,60);
                if(!re&&r.result>0&&r.count==(uint32_t)r.result&&r.count<=96)
                    rows[i].observed=portcheck_observed(r.bytes,r.count);
                if(re==KOS_SC_E_CANCELLED)stopped=1;
            }
        }else rows[i].state=PC_ERROR;
        if(h>0)(void)kos_tcp_cancel((uint32_t)h);
        ++finished;if(panel)pc_draw(rows,count,offset,ip_text,0);else pc_text(&rows[i]);
        if(stopped||unavailable)break;
        /* Sequential probes with no application payload; yield between ports. */
        if(!ping_sleep(10)){stopped=1;break;}
    }
    if(panel&&!stopped){
        pc_draw(rows,count,offset,ip_text,1);
        for(;;){
            int32_t k=kcurses_key();
            if(k=='q'||k=='Q'||k==3||k=='\r'||k=='\n'||k==27)break;
            if(k==(uint8_t)KOS_KEY_UP&&offset)offset--;
            if(k==(uint8_t)KOS_KEY_DOWN&&offset+visible<count)offset++;
            if(k==(uint8_t)KOS_KEY_UP||k==(uint8_t)KOS_KEY_DOWN)pc_draw(rows,count,offset,ip_text,1);
            if(!ping_sleep(1))break;
        }
    }
    if(unavailable)emit("portcheck: requires root, authorized entropy and on-link private IPv4 (normal image).\n");
    if(stopped)emit("portcheck: cancelled\n");
    if(panel){for(unsigned i=0;i<finished;i++)pc_text(&rows[i]);}
    emit("Expected service is conventional; observed is passive evidence only.\n");
    return stopped||unavailable?1:0;
}
