#include "lib.h"
#include <stddef.h>

unsigned long os_strlen(const char *s)
{
    unsigned long n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

int os_strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int os_strncmp(const char *a, const char *b, unsigned long n)
{
    while (n != 0 && *a != '\0' && *a == *b) {
        a++;
        b++;
        n--;
    }
    if (n == 0) {
        return 0;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

void os_puts(const char *s)
{
    os_write(1, s, os_strlen(s));
}

void os_putchar(char c)
{
    os_write(1, &c, 1);
}

/* Clang may lower aggregate initialization to memory calls even in freestanding
 * mode. These libc ABI shims are local to each user program. */
void *memset(void *dst, int byte, size_t n)
{
    volatile unsigned char *out = dst;
    for (size_t i = 0; i < n; ++i) out[i] = (unsigned char)byte;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    volatile unsigned char *out = dst;
    const unsigned char *in = src;
    for (size_t i = 0; i < n; ++i) out[i] = in[i];
    return dst;
}

#ifdef PLATFORM_ZYNQ
void __aeabi_memclr(void *dst, size_t n) { (void)memset(dst, 0, n); }
void __aeabi_memclr4(void *dst, size_t n) { (void)memset(dst, 0, n); }
void __aeabi_memclr8(void *dst, size_t n) { (void)memset(dst, 0, n); }
void __aeabi_memcpy(void *dst, const void *src, size_t n) { (void)memcpy(dst, src, n); }
void __aeabi_memcpy4(void *dst, const void *src, size_t n) { (void)memcpy(dst, src, n); }
void __aeabi_memcpy8(void *dst, const void *src, size_t n) { (void)memcpy(dst, src, n); }
#endif
