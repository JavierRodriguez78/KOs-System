#ifndef KOS_PORTCHECK_SERVICE_H
#define KOS_PORTCHECK_SERVICE_H
#include <kos/user_syscall.h>

/* A refused local enqueue emits no SYN. Only these statuses may wait
   for the previous owner slot to drain; never retry a network outcome. */
static inline int portcheck_retryable_open(int32_t result) {
    return result == KOS_SC_E_CAPACITY || result == KOS_SC_E_AGAIN;
}
/* A small conventional TCP port table, not a fingerprint database.
 * Only explicit passive greetings are classified; no raw banner is shown. */
static inline const char *portcheck_expected(unsigned port) {
    switch(port) {
    case 21:return "FTP";case 22:return "SSH/SFTP";case 23:return "Telnet";
    case 25:return "SMTP";case 53:return "DNS";case 80:return "HTTP";
    case 110:return "POP3";case 143:return "IMAP";case 443:return "HTTPS";
    case 445:return "SMB";case 465:return "SMTPS";case 587:return "Submission";
    case 993:return "IMAPS";case 995:return "POP3S";case 3306:return "MySQL";
    case 3389:return "RDP";case 5432:return "PostgreSQL";case 5900:return "VNC";case 6379:return "Redis";
    case 8080:return "HTTP-alt";default:return "?";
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
#endif
