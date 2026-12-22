#include <net/web_egress.hpp>
#include <process/user_network_grant.hpp>
#include <kos/portcheck_service.h>
#include <cstring>
#include <cassert>
#include <cstdio>
using namespace kos::net;
using namespace kos::process;
constexpr uint32_t local=0x0a00024du,mask=0xffffff00u,gateway=0x0a000202u,peer=0x0a000264u;
static_assert(PortcheckEndpoint(peer,22,local,mask,gateway));
static_assert(PortcheckEndpoint(peer,443,local,mask,gateway));
static_assert(!PortcheckEndpoint(0x08080808u,443,local,mask,gateway));
static_assert(!PortcheckEndpoint(0x0a000364u,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(0x0a0002ffu,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(local,22,local,mask,gateway));
static_assert(!PortcheckEndpoint(peer,0,local,mask,gateway));
static_assert(!PortcheckEndpoint(peer,65536,local,mask,gateway));
static_assert(!WebEndpoint(peer,22,local,mask,gateway));
static_assert(WebEndpoint(peer,443,local,mask,gateway));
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
static void banner(const char*s,const char*expected){
    assert(!std::strcmp(portcheck_observed(reinterpret_cast<const unsigned char*>(s),std::strlen(s)),expected));
}
int main(){
    banner("SSH-2.0-OpenSSH","SSH");banner("220 FTP ready","FTP");banner("220 host ESMTP ready","SMTP");
    banner("220 unknown greeting","220 greeting");banner("HTTP/1.1 200 OK","HTTP");banner("* OK IMAP ready","IMAP");
    banner("+OK POP3 hello","POP3");banner("","-");banner("malicious content","Unknown banner");
    unsigned char iac[]={255,251,1};assert(!std::strcmp(portcheck_observed(iac,sizeof(iac)),"Telnet IAC"));
    assert(!std::strcmp(portcheck_expected(22),"SSH/SFTP")&&!std::strcmp(portcheck_expected(443),"HTTPS"));
    std::puts("portcheck policy and passive service mapping PASS");
}
