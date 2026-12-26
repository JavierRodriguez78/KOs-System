#ifndef KOS_PORTCHECK_SERVICE_H
#define KOS_PORTCHECK_SERVICE_H
#include <kos/user_syscall.h>

/* A refused local enqueue emits no SYN. Only these statuses may wait
   for the previous owner slot to drain; never retry a network outcome. */
static inline int portcheck_retryable_open(int32_t result) {
    return result == KOS_SC_E_CAPACITY || result == KOS_SC_E_AGAIN;
}
#define PORTCHECK_MAX_PORTS 32u
static const uint16_t portcheck_defaults[PORTCHECK_MAX_PORTS]={
    21,22,23,25,53,80,110,111,135,139,143,389,443,445,465,587,
    631,636,993,995,1433,2049,3306,3389,5432,5900,6379,8000,8080,8443,8888,9090
};
/* Accept decimal ports and comma lists, but never ranges, zero, duplicates
 * or more than 32. Parse the entire invocation before initiating traffic. */
static inline int portcheck_append_ports(const char *s,uint16_t *ports,unsigned *count) {
    if(!s||!*s||!ports||!count||*count>PORTCHECK_MAX_PORTS)return 0;
    unsigned n=*count;
    while(*s){
        unsigned v=0,digits=0;
        while(*s>='0'&&*s<='9'){if(++digits>5)return 0;v=v*10u+(unsigned)(*s++-'0');if(v>65535)return 0;}
        if(!digits||!v||n==PORTCHECK_MAX_PORTS)return 0;
        for(unsigned j=0;j<n;++j)if(ports[j]==v)return 0;
        ports[n++]=(uint16_t)v;
        if(!*s)break;
        if(*s++!=','||!*s)return 0;
    }
    *count=n;return 1;
}
/* A small conventional TCP port table, not a fingerprint database.
 * Only explicit passive greetings are classified; no raw banner is shown. */
static inline const char *portcheck_expected(unsigned port) {
    switch(port) {
    case 21:return "FTP";case 22:return "SSH/SFTP";case 23:return "Telnet";
    case 25:return "SMTP";case 53:return "DNS";case 80:return "HTTP";
    case 110:return "POP3";case 111:return "rpcbind";case 135:return "RPC";
    case 139:return "NetBIOS";case 143:return "IMAP";case 389:return "LDAP";case 443:return "HTTPS";
    case 445:return "SMB";case 465:return "SMTPS";case 587:return "Submission";
    case 631:return "IPP";case 636:return "LDAPS";case 993:return "IMAPS";case 995:return "POP3S";
    case 1433:return "MS SQL";case 2049:return "NFS";case 3306:return "MySQL";
    case 3389:return "RDP";case 5432:return "PostgreSQL";case 5900:return "VNC";case 6379:return "Redis";
    case 8000:case 8080:case 8888:return "HTTP-alt";case 8443:return "HTTPS-alt";
    case 9090:return "Web-alt";default:return "?";
    }
}
static inline int portcheck_prefix(const unsigned char *b,unsigned n,const char *s) {
    for(unsigned i=0;s[i];i++)if(i>=n||b[i]!=(unsigned char)s[i])return 0;
    return 1;
}
static inline unsigned char portcheck_lower(unsigned char c) {
    return c>='A'&&c<='Z'?(unsigned char)(c+('a'-'A')):c;
}
static inline int portcheck_contains(const unsigned char *b,unsigned n,const char *s) {
    for(unsigned i=0;i<n;i++) {
        unsigned j=0;
        while(s[j]&&j<n-i&&portcheck_lower(b[i+j])==(unsigned char)s[j])++j;
        if(!s[j])return 1;
    }
    return 0;
}
static inline const char *portcheck_observed(const unsigned char *b,unsigned n) {
    if(!b||!n)return "-";
    if(n>96)n=96;
    if(portcheck_prefix(b,n,"SSH-2.0-")||portcheck_prefix(b,n,"SSH-1.99-"))return "SSH";
    if(n>=3&&b[0]==255&&b[1]>=251&&b[1]<=254)return "Telnet IAC";
    if(portcheck_prefix(b,n,"HTTP/1.1 ")||portcheck_prefix(b,n,"HTTP/1.0 "))return "HTTP";
    if(portcheck_prefix(b,n,"220 " )||portcheck_prefix(b,n,"220-")) {
        int smtp=portcheck_contains(b,n,"smtp"),ftp=portcheck_contains(b,n,"ftp");
        if(smtp&&!ftp)return "SMTP";
        if(ftp&&!smtp)return "FTP";
        return "220 greeting";
    }
    if(portcheck_prefix(b,n,"RFB "))return "VNC";
    if(portcheck_prefix(b,n,"+OK")&&portcheck_contains(b,n,"pop3"))return "POP3";
    if(portcheck_prefix(b,n,"* OK")&&portcheck_contains(b,n,"imap"))return "IMAP";
    return "Unknown banner";
}
enum portcheck_os {
    PC_OS_NONE=0, PC_OS_WINDOWS=1u,PC_OS_LINUX=2u,PC_OS_UBUNTU=4u,PC_OS_DEBIAN=8u,
    PC_OS_FREEBSD=16u,PC_OS_OPENBSD=32u,PC_OS_NETBSD=64u,PC_OS_DARWIN=128u
};
/* The server controls this text. It is an unverified hint, not proof of
 * the host OS; a proxy or container may report something else. Ignore
 * incomplete greetings, control bytes and arbitrary non-SSH payload. */
static inline unsigned portcheck_os_hint(const unsigned char *b,unsigned n) {
    if(!b||!n||n>96)return PC_OS_NONE;
    unsigned end=0;
    for(;end<n&&b[end]!='\n';++end){
        if(b[end]=='\r'){if(end+1>=n||b[end+1]!='\n')return 0;break;}
        if(b[end]<32||b[end]>126)return 0;
    }
    if(end==n)return 0;
    unsigned start=0;
    if(portcheck_prefix(b,end,"SSH-2.0-OpenSSH"))start=8;
    else if(portcheck_prefix(b,end,"SSH-1.99-OpenSSH"))start=9;
    else return 0;
    unsigned pos=start;
    while(pos<end&&b[pos]!=' ')++pos;
    // The explicit Windows build product ID, not "OpenSSH" by itself.
    unsigned result=0;
    if(portcheck_prefix(b+start,pos-start,"OpenSSH_for_Windows") &&
       (pos-start==19||b[start+19]=='_'))result|=PC_OS_WINDOWS;
    if(!portcheck_prefix(b+start,pos-start,"OpenSSH_") && result==0)return 0;
    for(unsigned i=pos;i<end;){
        while(i<end&&b[i]==' ')++i;
        unsigned j=i;while(j<end&&b[j]!=' '&&b[j]!='-'&&b[j]!='_')++j;
        unsigned bytes=j-i;
        if(bytes==6&&portcheck_prefix(b+i,bytes,"Ubuntu"))result|=PC_OS_UBUNTU;
        else if(bytes==6&&portcheck_prefix(b+i,bytes,"Debian"))result|=PC_OS_DEBIAN;
        else if(bytes==5&&portcheck_prefix(b+i,bytes,"Linux"))result|=PC_OS_LINUX;
        else if(bytes==7&&portcheck_prefix(b+i,bytes,"FreeBSD"))result|=PC_OS_FREEBSD;
        else if(bytes==7&&portcheck_prefix(b+i,bytes,"OpenBSD"))result|=PC_OS_OPENBSD;
        else if(bytes==6&&portcheck_prefix(b+i,bytes,"NetBSD"))result|=PC_OS_NETBSD;
        else if(bytes==6&&portcheck_prefix(b+i,bytes,"Darwin"))result|=PC_OS_DARWIN;
        while(i<end&&b[i]!=' ')++i;
    }
    return result;
}
static inline const char *portcheck_os_label(unsigned hints) {
    switch(hints){
    case PC_OS_NONE:return "Unknown";
    case PC_OS_WINDOWS:return "Windows";
    case PC_OS_LINUX:return "Linux";
    case PC_OS_UBUNTU:case PC_OS_UBUNTU|PC_OS_LINUX:return "Ubuntu/Linux";
    case PC_OS_DEBIAN:case PC_OS_DEBIAN|PC_OS_LINUX:return "Debian/Linux";
    case PC_OS_FREEBSD:return "FreeBSD";
    case PC_OS_OPENBSD:return "OpenBSD";
    case PC_OS_NETBSD:return "NetBSD";
    case PC_OS_DARWIN:return "Darwin/macOS";
    default:return "Mixed hints";
    }
}

#endif
