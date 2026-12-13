#include <stddef.h>
#include <stdint.h>

void *memset(void *dest, int value, size_t n) {
    unsigned char *p=dest;
    for (size_t i=0;i<n;++i)
        p[i]=(unsigned char)value;
    return dest;
}

void *memcpy(void *dest, const void *src, size_t n) {
    unsigned char *p=dest;
    const unsigned char *q=src;
    for (size_t i=0;i<n;++i)
        p[i]=q[i];
    return dest;
}

void *memmove(void *dest, const void *src, size_t n) {
    unsigned char *p=dest;
    const unsigned char *q=src;
    if ((uintptr_t)p>(uintptr_t)q && (uintptr_t)p-(uintptr_t)q<n) {
        while (n) {
            --n;
            p[n]=q[n];
        }
        return dest;
    }
    for (size_t i=0;i<n;++i)
        p[i]=q[i];
    return dest;
}

size_t strlen(const char *s) {
    size_t length=0;
    while (s[length])
        ++length;
    return length;
}

char *strchr(const char *s, int query) {
    const unsigned char needle=(unsigned char)query;
    for (; (unsigned char)*s!=needle; ++s)
        if (!*s)
            return NULL;
    return (char *)s;
}

int memcmp(const void *l, const void *r, size_t n) {
    const unsigned char *p=l,*q=r;
    for (size_t i=0;i<n;++i)
        if (p[i]!=q[i])
            return (int)p[i]-(int)q[i];
    return 0;
}
