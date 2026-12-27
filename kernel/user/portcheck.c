/* Dedicated protected diagnostic app. No legacy API table or raw NIC. */
#include <kos/user_net.h>
#include <kos/user_media.h>
#include <kos/kcurses.h>
#include <lib/libc/keys.h>
#include "diagnostic_io.h"
static kos_kcurses_t console_surface;
#include <kos/user_tcp.h>
#include <kos/portcheck_service.h>
enum pc_state { PC_PENDING, PC_CHECKING, PC_OPEN, PC_CLOSED, PC_TIMEOUT, PC_DENIED, PC_ERROR, PC_DISABLED, PC_CANCELLED, PC_SKIPPED, PC_BUSY };
typedef struct { uint16_t port; unsigned char state; const char *observed; int32_t error; } pc_row;
enum pc_phase { PC_RUNNING, PC_COMPLETE, PC_STOPPED };
/* Everything the panel shows; the probe loop and the waits both redraw it. */
typedef struct {
    pc_row *rows; unsigned count, offset, done, current, spin, phase, panel;
    const char *ip; uint32_t start_ms, end_ms, window;
    unsigned draw_failed, os_hints, os_sources, os_first_port;
    char reason[80], hint[80];
} pc_view;
static const char* pc_state(unsigned s) {
    switch(s){case PC_CHECKING:return "CHECKING";case PC_OPEN:return "OPEN";case PC_CLOSED:return "CLOSED";
    case PC_TIMEOUT:return "NO REPLY";case PC_DENIED:return "DENIED";case PC_ERROR:return "NET ERROR";
    case PC_BUSY:return "BUSY";case PC_DISABLED:return "DISABLED";case PC_CANCELLED:return "CANCELLED";case PC_SKIPPED:return "SKIPPED";
    default:return "PENDING";}
}
static uint8_t pc_color(unsigned s){
    return s==PC_OPEN?0x0a:s==PC_CLOSED?0x0c:s==PC_TIMEOUT||s==PC_DENIED||s==PC_BUSY?0x0e:s==PC_CHECKING?0x0b:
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
    if(!have){
        pc_cat(v->reason,&n,"No IPv4 address yet.");
        pc_cat(v->hint,&h,"Wait for DHCP (see ifconfig) and try again.");
        return;
    }
    if(!disabled && pc_private(ip) && (ip&net.mask)!=(net.ip&net.mask)){
        pc_cat(v->reason,&n,"Denied: private target outside local subnet.");
        pc_cat(v->hint,&h,"Local network ");pc_cat_ip(v->hint,&h,net.ip&net.mask);
        pc_cat(v->hint,&h,"/");pc_cat_num(v->hint,&h,pc_prefix_len(net.mask));
        return;
    }
    if(!disabled && !pc_private(ip) && (ip&net.mask)!=(net.ip&net.mask) && !net.gateway){
        pc_cat(v->reason,&n,"Denied: no gateway for remote IPv4.");
        pc_cat(v->hint,&h,"Configure the IPv4 gateway (see ifconfig).");
        return;
    }
    if(disabled){
        pc_cat(v->reason,&n,"TCP unavailable: entropy, route or network.");
        pc_cat(v->hint,&h,"Check ifconfig and trusted entropy boot policy.");
        return;
    }
    pc_cat(v->reason,&n,"Denied: target or foreground root policy.");
    pc_cat(v->hint,&h,"Use an authorized unicast target from root.");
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
static void pc_os_summary(const pc_view*v,char*b){
    unsigned n=0;b[0]=0;pc_cat(b,&n,"OS hint: ");
    pc_cat(b,&n,portcheck_os_label(v->os_hints));
    if(v->os_sources){
        pc_cat(b,&n," (SSH:");pc_cat_num(b,&n,v->os_first_port);
        if(v->os_sources>1){pc_cat(b,&n," +");pc_cat_num(b,&n,v->os_sources-1);}
        pc_cat(b,&n,")");
    }
}
static void pc_scroll(pc_view*v,int delta,unsigned visible){
    const unsigned max=v->count>visible?v->count-visible:0;
    int offset=(int)v->offset+delta;
    v->offset=(unsigned)(offset<0?0:offset>(int)max?(int)max:offset);
}
/* Use the desktop's bounded maximized-window ABI, without changing the
   small window limit for other Ring 3 programs. */
extern const uint8_t pc_font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");
enum { PC_MAX_W=800, PC_MAX_H=600, PC_TABLE_Y=71, PC_FOOTER=34 };
static uint32_t pc_pixels[PC_MAX_W*PC_MAX_H];
static unsigned pc_w=KOS_USER_GFX_WIDTH, pc_h=KOS_USER_GFX_HEIGHT;
static unsigned pc_row_height=9, pc_gui_rows=15;
static void pc_layout(unsigned w,unsigned h){
    pc_w=w;pc_h=h;
    unsigned available=h-PC_FOOTER-PC_TABLE_Y;
    pc_row_height=available/PORTCHECK_MAX_PORTS;
    if(pc_row_height<9)pc_row_height=9;
    if(pc_row_height>14)pc_row_height=14;
    pc_gui_rows=available/pc_row_height;
}
static void pc_rect(unsigned x,unsigned y,unsigned w,unsigned h,uint32_t color){
    for(unsigned ry=y;ry<y+h&&ry<pc_h;++ry)
        for(unsigned rx=x;rx<x+w&&rx<pc_w;++rx)pc_pixels[ry*pc_w+rx]=color;
}
static void pc_gtext(unsigned x,unsigned y,const char*s,unsigned max,uint32_t color){
    for(unsigned i=0;i<max&&s[i]&&x+i*8+8<=pc_w;++i){
        unsigned c=(unsigned char)s[i];if(c<32||c>126)c='?';
        const uint8_t*g=pc_font[c-32];
        for(unsigned r=0;r<8;++r)for(unsigned b=0;b<8;++b)
            if(g[r]&(1u<<b))pc_rect(x+i*8+b,y+r,1,1,color);
    }
}
static void pc_gwrap(unsigned y,const char*s,uint32_t color){
    unsigned cols=(pc_w-16)/8,n=length(s),first=n>cols?cols:n;
    if(n>cols)while(first>0&&s[first]!=' ')--first;
    if(!first)first=cols;
    pc_gtext(8,y,s,first,color);
    if(n>first){if(s[first]==' ')++first;pc_gtext(8,y+10,s+first,cols,color);}
}
static int32_t pc_window_open(void){
    kos_gfx_window_desc_t desc={sizeof(desc),KOS_GFX_ABI_VERSION,PC_MAX_W,PC_MAX_H,
        KOS_GFX_FORMAT_XRGB8888,KOS_GFX_WINDOW_MAXIMIZED,"KOs Portcheck"};
    int32_t h=kos_user_gfx_open(&desc);
    if(h>0){
        /* The first event is generated atomically by the desktop at open.
           Use its actual client size, not the requested maximum. */
        kos_gfx_event_t ev;
        if(kos_user_gfx_event((uint32_t)h,&ev)==1&&ev.type==KOS_GFX_EVENT_RESIZE&&
           KOS_GFX_RESIZE_W(ev)>=KOS_USER_GFX_WIDTH&&KOS_GFX_RESIZE_W(ev)<=PC_MAX_W&&
           KOS_GFX_RESIZE_H(ev)>=KOS_USER_GFX_HEIGHT&&KOS_GFX_RESIZE_H(ev)<=PC_MAX_H){
            pc_layout(KOS_GFX_RESIZE_W(ev),KOS_GFX_RESIZE_H(ev));
            return h;
        }
        (void)kos_user_gfx_close((uint32_t)h);
    }
    /* A small desktop or an unavailable maximized surface keeps the prior
       320x240 window and scrollable table. */
    desc.width=KOS_USER_GFX_WIDTH;desc.height=KOS_USER_GFX_HEIGHT;desc.flags=0;
    pc_layout(desc.width,desc.height);
    return kos_user_gfx_open(&desc);
}
static const char* pc_short_state(unsigned s){
    return s==PC_CHECKING?"CHECKING":pc_state(s);
}
static uint32_t pc_gcolor(unsigned state){
    return state==PC_OPEN?0x55ff55:state==PC_CLOSED?0xff5555:
        state==PC_TIMEOUT||state==PC_DENIED||state==PC_BUSY?0xffff55:state==PC_CHECKING?0x55ffff:0xcbd5e1;
}
static void pc_gdraw(pc_view*v){
    const uint32_t bg=0x0e131b, ink=0xcbd5e1, accent=0x55ffff, muted=0x8899ac;
    char line[80];unsigned n=0;line[0]=0;
    const unsigned cols=(pc_w-16)/8, bar=pc_w-16;
    const unsigned state_x=pc_w>=480?64:48, expected_x=pc_w>=480?176:124,
                   observed_x=pc_w>=480?320:208;
    const unsigned footer=pc_h-PC_FOOTER;
    pc_rect(0,0,pc_w,pc_h,bg);pc_rect(0,0,pc_w,23,0x20344a);
    pc_gtext(8,4,"PORTCHECK | TCP diagnostics",cols,accent);
    pc_gtext(8,14,v->ip,cols,ink);
    if(v->phase==PC_RUNNING){
        pc_cat_num(line,&n,v->done);pc_cat(line,&n,"/");pc_cat_num(line,&n,v->count);
        pc_cat(line,&n," checked  ");
        if(v->current<v->count){pc_cat(line,&n,"port ");pc_cat_num(line,&n,v->rows[v->current].port);pc_cat(line,&n,"  ");}
        pc_cat_seconds(line,&n,pc_now()-v->start_ms);
        pc_gtext(8,27,line,cols,accent);
        pc_rect(8,39,bar,4,0x293d53);pc_rect(8,39,v->done*bar/v->count,4,0x55ffff);
        pc_gtext(8,46,"Q or Esc cancels",cols,muted);
    }else if(v->phase==PC_COMPLETE){
        pc_gtext(8,27,"Complete - Q or Esc exits",cols,accent);
        pc_summary(v,line);pc_gwrap(38,line,ink);
    }else{
        pc_gtext(8,27,"Stopped - Q or Esc exits",cols,0xffff55);
        pc_gwrap(38,v->reason,0xff5555);
    }
    pc_rect(0,58,pc_w,12,0x273b50);
    pc_gtext(4,60,"PORT",5,ink);pc_gtext(state_x,60,"STATE",9,ink);
    pc_gtext(expected_x,60,"EXPECTED",10,ink);pc_gtext(observed_x,60,"OBSERVED",14,ink);
    for(unsigned i=0;i<pc_gui_rows&&v->offset+i<v->count;++i){
        const pc_row*r=&v->rows[v->offset+i];unsigned y=PC_TABLE_Y+i*pc_row_height;
        if(i&1)pc_rect(0,y,pc_w,pc_row_height,0x192331);
        n=0;line[0]=0;pc_cat_num(line,&n,r->port);
        pc_gtext(4,y,line,5,ink);pc_gtext(state_x,y,pc_short_state(r->state),9,pc_gcolor(r->state));
        pc_gtext(expected_x,y,portcheck_expected(r->port),10,ink);
        if(r->error<0){
            n=0;line[0]=0;pc_cat(line,&n,"err -");pc_cat_num(line,&n,(uint32_t)(-(int64_t)r->error));
            pc_gtext(observed_x,y,line,14,ink);
        }else pc_gtext(observed_x,y,r->observed?r->observed:"-",14,ink);
    }
    if(v->phase==PC_STOPPED)pc_gwrap(footer+12,v->hint,muted);
    else {
        pc_os_summary(v,line);pc_gtext(8,footer+2,line,cols,accent);
        n=0;line[0]=0;
        pc_cat_num(line,&n,v->offset+1);pc_cat(line,&n,"-");
        pc_cat_num(line,&n,v->count-v->offset>pc_gui_rows?v->offset+pc_gui_rows:v->count);
        pc_cat(line,&n,"/");pc_cat_num(line,&n,v->count);
        if(v->count>pc_gui_rows)pc_cat(line,&n,"  Up/Down, PgUp/PgDn");
        pc_gtext(8,footer+13,line,cols,muted);
        pc_gtext(8,footer+24,"OS is hint only; no reply != closed",cols,muted);
    }
    const kos_gfx_surface_t surface={sizeof(surface),KOS_GFX_FORMAT_XRGB8888,
        pc_w,pc_h,pc_w*4,pc_w*pc_h*4,pc_pixels};
    if(call(KOS_SC_GFX_PRESENT,v->window,(uint32_t)&surface,sizeof(surface))<0)v->draw_failed=1;
}
static int pc_stopped(pc_view*v){
    if(v->draw_failed)return 1;
    if(!v->window)return ping_stopped();
    for(unsigned i=0;i<8;++i){
        kos_gfx_event_t ev;
        int32_t r=kos_user_gfx_event(v->window,&ev);
        if(r==KOS_SC_E_AGAIN||r==0)break;
        if(r<0||ev.type==KOS_GFX_EVENT_CLOSE)return 1;
        /* Enter launches the command from the terminal and can still be
           held/repeated when focus transfers to this new window. It must not
           cancel the diagnostic. Only the advertised Q/Esc and Ctrl+C do. */
        if(ev.type==KOS_GFX_EVENT_KEY_DOWN&&(ev.key=='q'||ev.text=='q'||ev.text=='Q'||
           ev.key==KOS_GFX_KEY_ESCAPE||
           (ev.key=='c'&&(ev.modifiers&KOS_GFX_MOD_CTRL))))return 1;
        if(ev.type==KOS_GFX_EVENT_KEY_DOWN&&v->phase!=PC_RUNNING){
            unsigned prev=v->offset;
            if(ev.key==KOS_GFX_KEY_UP)pc_scroll(v,-1,pc_gui_rows);
            if(ev.key==KOS_GFX_KEY_DOWN)pc_scroll(v,1,pc_gui_rows);
            if(ev.key==KOS_GFX_KEY_PAGEUP)pc_scroll(v,-(int)pc_gui_rows,pc_gui_rows);
            if(ev.key==KOS_GFX_KEY_PAGEDOWN)pc_scroll(v,(int)pc_gui_rows,pc_gui_rows);
            if(prev!=v->offset)pc_gdraw(v);
        }
    }
    return 0;
}
static void pc_draw(pc_view*v) {
    static const char spinner[]="|/-\\";
    if(v->window){pc_gdraw(v);return;}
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
        if(r->error<0){unsigned n=0;line[0]=0;pc_cat(line,&n,"err -");pc_cat_num(line,&n,(uint32_t)(-(int64_t)r->error));
            kcurses_text(&console_surface,38,y,line,0x07);}
        else kcurses_text(&console_surface,38,y,r->observed?r->observed:"-",0x07);
    }
    if(info.rows>=2){
        if(v->phase==PC_STOPPED)kcurses_text(&console_surface,1,info.rows-2,v->hint,0x07);
        else {
            kcurses_text(&console_surface,1,info.rows-2,"Expected != verified. No reply is not closed.",0x08);
            pc_os_summary(v,line);kcurses_text(&console_surface,1,info.rows-1,line,0x0b);
        }
    }
    (void)kcurses_present(&console_surface);
}
static int pc_decimal(unsigned n){
    char b[11];unsigned i=10;b[i]=0;do{b[--i]=(char)('0'+n%10);n/=10;}while(n);
    return emit(b+i);
}
static void pc_text(const pc_row*r){
    pc_decimal(r->port);emit(" ");emit(pc_state(r->state));emit(" ");
    emit(portcheck_expected(r->port));emit(" ");
    if(r->error<0){emit("err -");pc_decimal((uint32_t)(-(int64_t)r->error));}
    else {emit(r->observed?r->observed:"-");}
    emit("\n");
}
/* Consume exactly one reply or a bounded wait; Q cancels the owned handle.
   The panel's spinner and clock advance while waiting. */
static int32_t pc_open(pc_view*v,uint32_t ip,uint16_t port){
    // CANCEL revokes the handle immediately, but the worker still has
    // to dispose of its PCB and release the one-stream-per-owner slot.
    // Wait only on a local refused enqueue, which emitted no SYN.
    int32_t r=KOS_SC_E_CAPACITY;
    for(unsigned i=0;i<100;++i){
        if(pc_stopped(v))return KOS_SC_E_CANCELLED;
        r=kos_tcp_connect_ipv4(ip,port,1200);
        if(!portcheck_retryable_open(r))return r;
        if(!ping_sleep(1))return KOS_SC_E_CANCELLED;
        if(v->panel&&i%8==7){v->spin++;pc_draw(v);}
    }
    return r;
}
static int pc_poll(pc_view*v,uint32_t h,kos_user_tcp_result_t*r,unsigned ticks){
    for(unsigned i=0;i<ticks;i++){
        if(pc_stopped(v))return KOS_SC_E_CANCELLED;
        int32_t e=kos_tcp_poll(h,r);
        if(e!=KOS_SC_E_AGAIN)return e;
        if(!ping_sleep(1))return KOS_SC_E_CANCELLED;
        if(v->panel&&i%8==7){v->spin++;pc_draw(v);}
    }
    return KOS_SC_E_TIMEOUT;
}
int main(int argc,char**argv){
    const char*usage="Usage: portcheck [--text] IPV4 [PORT[,PORT] ...]\n"
        "One on-link private or routed public IPv4; max 32 unique TCP ports.\n"
        "Defaults: 32 common TCP ports. OS: unverified SSH greeting hint only.\n"
        "Check only authorized targets; Q cancels.\n"
        "Requires a root foreground shell and trusted entropy.\n";
    int at=1,text=0;
    uint16_t cs;
    __asm__ volatile ("mov %%cs, %0" : "=r"(cs));
    if ((cs & 3u) != 3u) return 1;
    if(argc==2&&(eq(argv[1],"-h")||eq(argv[1],"--help")))
        return emit(usage)&&emit("Execution: Ring 3 (CPL3)\n")?0:1;
    if(at<argc&&eq(argv[at],"--text")){text=1;++at;}
    uint32_t ip;
    if(at==argc||!parse_ipv4(argv[at],&ip)){emit(usage);return 1;}
    const char*ip_text=argv[at++];
    pc_row rows[PORTCHECK_MAX_PORTS]={0};unsigned count=0;
    uint16_t selected[PORTCHECK_MAX_PORTS]={0};
    if(at==argc){count=PORTCHECK_MAX_PORTS;for(unsigned i=0;i<count;++i)selected[i]=portcheck_defaults[i];}
    else for(;at<argc;++at){
        if(!portcheck_append_ports(argv[at],selected,&count)){
            emit("portcheck: invalid, duplicate or excessive ports\n");emit(usage);return 1;
        }
    }
    for(unsigned i=0;i<count;++i)rows[i].port=selected[i];
    kos_top_panel_info_t info;
    pc_view v={0};
    v.rows=rows;v.count=count;v.ip=ip_text;
    const int32_t features=kos_user_media_features();
    if(!text&&features>=0&&(features&KOS_USER_MEDIA_GFX)){
        int32_t h=pc_window_open();
        if(h<=0){emit("portcheck: cannot open graphical window\n");return 1;}
        v.window=(uint32_t)h;v.panel=1;
    }else v.panel=!text&&kcurses_query(&info)==KOS_SC_OK&&info.rows>=8;
    unsigned visible=v.window?pc_gui_rows:v.panel?info.rows-6:0,stopped=0,unavailable=0;
    v.start_ms=pc_now();
    if(!v.panel){
        emit("Checking ");pc_decimal(count);emit(count==1?" TCP port on ":" TCP ports on ");
        emit(ip_text);emit(" (Q cancels)...\nPORT STATE EXPECTED OBSERVED\n");
    }
    for(unsigned i=0;i<count;i++){
        if(pc_stopped(&v)){stopped=1;break;}
        if(v.panel&&i>=v.offset+visible)v.offset=i-visible+1;
        v.current=i;rows[i].state=PC_CHECKING;pc_draw(&v);
        if(pc_stopped(&v)){stopped=1;break;}
        int32_t h=pc_open(&v,ip,rows[i].port),e=h;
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
                if(!re&&r.result>0&&r.count==(uint32_t)r.result&&r.count<=96){
                    rows[i].observed=portcheck_observed(r.bytes,r.count);
                    unsigned hint=portcheck_os_hint(r.bytes,r.count);
                    if(hint){
                        if(!v.os_sources)v.os_first_port=rows[i].port;
                        v.os_hints|=hint;++v.os_sources;
                    }
                }
                if(re==KOS_SC_E_CANCELLED)stopped=1;
            }
        }else if(portcheck_retryable_open(e)){rows[i].state=PC_BUSY;rows[i].error=e;}
        else {rows[i].state=PC_ERROR;rows[i].error=e;}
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
    if(v.window){
        if(!stopped){
            pc_draw(&v);
            while(!pc_stopped(&v)&&ping_sleep(1)){}
        }
        (void)call(KOS_SC_GFX_CLOSE,v.window,0,0);
        // Keep the results in the dedicated window, not the terminal.
        return stopped||unavailable||v.draw_failed?1:0;
    }
    if(v.panel&&!stopped){
        pc_draw(&v);
        for(;;){
            int32_t k=kcurses_key();
            if(k=='q'||k=='Q'||k==3||k=='\r'||k=='\n'||k==27)break;
            unsigned previous=v.offset;
            if(k==(uint8_t)KOS_KEY_UP)pc_scroll(&v,-1,visible);
            if(k==(uint8_t)KOS_KEY_DOWN)pc_scroll(&v,1,visible);
            if(k==(uint8_t)KOS_KEY_PAGEUP)pc_scroll(&v,-(int)visible,visible);
            if(k==(uint8_t)KOS_KEY_PAGEDOWN)pc_scroll(&v,(int)visible,visible);
            if(v.offset!=previous)pc_draw(&v);
            if(!ping_sleep(1))break;
        }
    }
    if(v.panel){for(unsigned i=0;i<v.done;i++)pc_text(&rows[i]);}
    if(unavailable){emit("portcheck: ");emit(v.reason);emit("\nportcheck: ");emit(v.hint);emit("\n");}
    else if(!stopped){char line[80];pc_summary(&v,line);emit(line);emit("\n");
        pc_os_summary(&v,line);emit(line);emit("\n");}
    if(stopped)emit("portcheck: cancelled\n");
    emit("Expected service is conventional; observed is passive evidence only.\n");
    return stopped||unavailable?1:0;
}
