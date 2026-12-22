/* Minimal freestanding platform adapter, not cryptographic primitives. */
#include <stddef.h>
#include <string.h>
#include <mbedtls/platform_util.h>

char *strchr(const char *s,int c) {
    unsigned char ch=(unsigned char)c;
    for(;;++s) {
        if((unsigned char)*s==ch)return (char*)s;
        if(!*s)return NULL;
    }
}
void mbedtls_platform_zeroize(void *buf,size_t len) {
    volatile unsigned char *p=buf;
    while(len--)*p++=0;
}
