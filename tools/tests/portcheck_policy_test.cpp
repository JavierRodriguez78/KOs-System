#include <net/web_egress.hpp>
#include <net/user_tcp_mailbox.hpp>
#include <process/user_network_grant.hpp>
#include <kos/portcheck_service.h>
#include <cstring>
#include <cassert>
#include <cstdio>
#include <initializer_list>
using namespace kos::net;
using namespace kos::process;
constexpr uint32_t local=0x0a00024du,mask=0xffffff00u,gateway=0x0a000202u,peer=0x0a000264u;
static_assert(PortcheckEndpoint(peer,22,local,mask,gateway));
static_assert(PortcheckEndpoint(peer,443,local,mask,gateway));
// Public unicast may use the configured routed gateway; never bypass it.
constexpr uint32_t routed=0xc633642au; // documentation address: isolated fixture only
static_assert(PortcheckEndpoint(routed,22,local,mask,gateway));
static_assert(PortcheckEndpoint(routed,443,local,mask,gateway));
static_assert(!PortcheckEndpoint(routed,443,local,mask,0));
static_assert(!PortcheckEndpoint(routed,443,local,0xff00ff00u,gateway));
static_assert(!PortcheckEndpoint(routed,443,local,mask,0x0a000302u));
static_assert(!PortcheckEndpoint(0x64400001u,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(0x7f000001u,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(0xa9fe0001u,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(0xe0000001u,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(0xffffffffu,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(0x0a000364u,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(0x0a0002ffu,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(local,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(peer,0,local,mask,gateway));
static_assert(!PortcheckEndpoint(peer,65536,local,mask,gateway));
static_assert(!WebEndpoint(peer,22,local,mask,gateway));
static_assert(WebEndpoint(peer,443,local,mask,gateway));
// ipinfo's WHOIS (#444): port 43 of a public address, through the gateway only
static_assert(WhoisEndpoint(0xc000201eu,43,local,mask,gateway));            // whois.iana.org
static_assert(!WhoisEndpoint(0xc000201eu,44,local,mask,gateway));
static_assert(!WhoisEndpoint(0xc000201eu,443,local,mask,gateway));
static_assert(!WhoisEndpoint(peer,43,local,mask,gateway));                  // the LAN
static_assert(!WhoisEndpoint(0xc0a80101u,43,local,mask,gateway));          // RFC 1918
static_assert(!WhoisEndpoint(0xac100001u,43,local,mask,gateway));
static_assert(!WhoisEndpoint(0x64400001u,43,local,mask,gateway));          // carrier-grade NAT
static_assert(!WhoisEndpoint(0x7f000001u,43,local,mask,gateway));          // loopback
static_assert(!WhoisEndpoint(0xa9fe0001u,43,local,mask,gateway));          // link-local
static_assert(!WhoisEndpoint(0xe0000001u,43,local,mask,gateway));          // multicast
static_assert(!WhoisEndpoint(0xc000201eu,43,local,mask,0));                // no gateway
// TCP connect to public port 43 is permitted; no WHOIS query or application
// payload can be sent by this diagnostic role (WRITE is still denied).
static_assert(PortcheckEndpoint(0xc000201eu,43,local,mask,gateway));
static_assert(!WebEndpoint(routed,22,local,mask,gateway));
constexpr auto p=UserTcpProfile::PortcheckApplication;
constexpr auto role=UserProcessContext::TcpPortcheck;
static_assert(AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4,1,0,true,false,p,role).owner);
static_assert(AuthorizeUserNetworkOp(KOS_SC_TCP_READ,1,0,true,false,p,role).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_WRITE,1,0,true,false,p,role).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_LISTEN_IPV4,1,0,true,false,p,role).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_DNS_START,1,0,true,true,p,role).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4,1,1,true,false,p,role).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4,1,0,false,false,p,role).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4,1,0,true,false,p,UserProcessContext::TcpPrivateClient).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4,1,0,true,false,UserTcpProfile::PrivateCombinedApplication,role).owner);
// ipinfo's RDAP (#444): port 443 of a public address via the gateway; the
// syscall also limits it to the servers the launcher chose (user_syscall.cpp)
static_assert(RdapEndpoint(0xc0a1c8e1u,443,local,mask,gateway));
static_assert(!RdapEndpoint(0xc0a1c8e1u,80,local,mask,gateway));            // never plaintext
static_assert(!RdapEndpoint(0xc0a1c8e1u,43,local,mask,gateway));
static_assert(!RdapEndpoint(peer,443,local,mask,gateway));                  // the LAN
static_assert(!RdapEndpoint(0xc0a80101u,443,local,mask,gateway));
static_assert(!RdapEndpoint(0x7f000001u,443,local,mask,gateway));
static_assert(!RdapEndpoint(0xc0a1c8e1u,443,local,mask,0));
constexpr auto rdap=UserProcessContext::TcpIpinfo;
static_assert(AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4,1,1000,true,false,p,rdap).owner);   // any user
static_assert(AuthorizeUserNetworkOp(KOS_SC_TCP_WRITE,1,0,true,false,p,rdap).owner);
static_assert(AuthorizeUserNetworkOp(KOS_SC_TCP_READ,1,0,true,false,p,rdap).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_LISTEN_IPV4,1,0,true,false,p,rdap).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_ACCEPT,1,0,true,false,p,rdap).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_DNS_START,1,0,true,true,p,rdap).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4,1,0,false,false,p,rdap).owner);
static_assert(!AuthorizeUserNetworkOp(KOS_SC_TCP_CONNECT_IPV4,1,0,true,false,UserTcpProfile::PrivateClientApplication,rdap).owner);
// Only the two registry endpoints and the exact inspected host, never a fourth.
constexpr UserNetworkGrant cert_grant{1u | kIsolatedPidBit, 1000, rdap, {0xc0a1c8e1u, 0x08080808u, routed}};
static_assert(AllowsIpinfoEndpoint(cert_grant, cert_grant.servers[0], 443));
static_assert(AllowsIpinfoEndpoint(cert_grant, cert_grant.servers[1], 443));
static_assert(AllowsIpinfoEndpoint(cert_grant, routed, 443));
static_assert(!AllowsIpinfoEndpoint(cert_grant, routed + 1, 443));
static_assert(!AllowsIpinfoEndpoint(cert_grant, routed, 80));
static_assert(!AllowsIpinfoEndpoint(cert_grant, 0, 443));
static_assert(!AllowsIpinfoEndpoint(UserNetworkGrant{}, routed, 443));
static_assert(!AllowsIpinfoEndpoint(UserNetworkGrant{1u,0,role,{routed,0,0}}, routed, 443));
static_assert(!AllowsIpinfoEndpoint(UserNetworkGrant{1u,0,rdap,{0,0,0}}, 0, 443));
static void banner(const char*s,const char*expected){
    assert(!std::strcmp(portcheck_observed(reinterpret_cast<const unsigned char*>(s),std::strlen(s)),expected));
}
static unsigned hint(const char *s){return portcheck_os_hint(reinterpret_cast<const unsigned char*>(s),std::strlen(s));}
int main(){
    unsigned count=0;uint16_t ports[PORTCHECK_MAX_PORTS]{};
    assert(portcheck_append_ports("22,80,443",ports,&count)&&count==3&&ports[2]==443);
    assert(portcheck_append_ports("65535",ports,&count)&&count==4);
    for(const char* bad:{"0","65536","22","80,9000","23,","23,,24","23-24","00000000001","-1","1x",""}) {
        unsigned before=count;assert(!portcheck_append_ports(bad,ports,&count)&&count==before);
    }
    for(unsigned i=1;i<=28;++i)if(i!=22){char buf[6];std::snprintf(buf,sizeof(buf),"%u",i);assert(portcheck_append_ports(buf,ports,&count));}
    assert(portcheck_append_ports("29",ports,&count)&&count==PORTCHECK_MAX_PORTS);
    assert(!portcheck_append_ports("30",ports,&count));
    for(unsigned i=0;i<PORTCHECK_MAX_PORTS;++i){
        assert(std::strcmp(portcheck_expected(portcheck_defaults[i]),"?"));
        for(unsigned j=0;j<i;++j)assert(portcheck_defaults[i]!=portcheck_defaults[j]);
    }
    assert(hint("SSH-2.0-OpenSSH_9.6p1 Ubuntu-3ubuntu1\r\n")==PC_OS_UBUNTU);
    assert(hint("SSH-2.0-OpenSSH_9.2p1 Debian-2+deb12u7\r\n")==PC_OS_DEBIAN);
    assert(hint("SSH-2.0-OpenSSH_for_Windows_9.5\r\n")==PC_OS_WINDOWS);
    assert(hint("SSH-2.0-OpenSSH_9.2 FreeBSD-20231006\r\n")==PC_OS_FREEBSD);
    assert(hint("SSH-2.0-OpenSSH_9.2 OpenBSD\r\n")==PC_OS_OPENBSD);
    assert(hint("SSH-2.0-OpenSSH_9.2 Darwin\r\n")==PC_OS_DARWIN);
    assert(hint("SSH-2.0-OpenSSH_9.2\r\n")==0);
    assert(hint("SSH-2.0-OpenSSH_9.2 Debian")==0);
    assert(hint("SSH-2.0-OpenSSH_9.2 NotDebian\r\n")==0);
    assert(hint("SSH-2.0-Dropbear Debian\r\n")==0);
    assert(hint("220 Windows FTP ready\r\n")==0);
    assert(hint("SSH-2.0-OpenSSH_9.2 Debian\x1b\r\n")==0);
    assert(hint("SSH-2.0-OpenSSH_for_WindowsFake\r\n")==0);
    assert(hint("SSH-2.0-OpenSSH_9.2 Debian Windows\r\n")==PC_OS_DEBIAN);
    assert(!std::strcmp(portcheck_os_label(PC_OS_WINDOWS|PC_OS_DEBIAN),"Mixed hints"));
    assert(!std::strcmp(portcheck_os_label(0),"Unknown"));

    // One foreground owner can have one stream. Revocation does not
    // release that slot until the worker has disposed of the PCB.
    UserTcpMailbox box;
    UserTcpMailbox::Command request{};
    request.op=UserTcpMailbox::Op::Connect;request.ipv4=routed;request.port=22;request.timeout_ms=1200;
    const auto first=box.open(11,request,0);
    assert(first && box.cancel(11,first));
    request.port=23;
    assert(!box.open(11,request,0)); // local refusal, no second SYN queued
    UserTcpMailbox::Job abort{};
    assert(box.take(0,abort) && abort.command.op==UserTcpMailbox::Op::Abort);
    assert(!box.open(11,request,0) && box.finish(abort,{}));
    assert(box.open(11,request,0)); // exactly one fresh enqueue after cleanup
    assert(portcheck_retryable_open(KOS_SC_E_CAPACITY));
    assert(portcheck_retryable_open(KOS_SC_E_AGAIN));
    assert(!portcheck_retryable_open(KOS_SC_OK));
    assert(!portcheck_retryable_open(KOS_SC_E_CONNREFUSED));
    assert(!portcheck_retryable_open(KOS_SC_E_TIMEOUT));
    assert(!portcheck_retryable_open(KOS_SC_E_ACCESS));
    assert(!portcheck_retryable_open(KOS_SC_E_IO));
    banner("SSH-2.0-OpenSSH","SSH");banner("220 FTP ready","FTP");banner("220 host ESMTP ready","SMTP");
    banner("220 unknown greeting","220 greeting");banner("HTTP/1.1 200 OK","HTTP");banner("* OK IMAP ready","IMAP");
    banner("+OK POP3 hello","POP3");banner("","-");banner("malicious content","Unknown banner");
    unsigned char iac[]={255,251,1};assert(!std::strcmp(portcheck_observed(iac,sizeof(iac)),"Telnet IAC"));
    banner("RFB 003.008\n","VNC");assert(!std::strcmp(portcheck_expected(5900),"VNC"));
    assert(!std::strcmp(portcheck_expected(22),"SSH/SFTP")&&!std::strcmp(portcheck_expected(443),"HTTPS"));
    std::puts("portcheck policy and passive service mapping PASS");
}
