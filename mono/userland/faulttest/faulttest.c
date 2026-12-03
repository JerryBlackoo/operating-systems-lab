#include "userland/lib.h"

#define PAGES 96

int main(void)
{
    char *base = (char *)os_sbrk(PAGES * 4096);
    int bad = 0;

    if ((long)base < 0) {
        os_puts("sbrk failed\n");
        return 1;
    }

    for (int i = 0; i < PAGES; i++) {
        base[i * 4096] = (char)(i + 1);
    }
#ifdef MONO_VERIFY
    const char path[] = "/motd";
    /* The low page has been evicted by touching the rest of the heap. Make
     * the kernel, not a user-mode load, bring it back via a real read syscall. */
    long fd = os_open(path, OS_O_RDONLY);
    if (fd < 0 || os_read((int)fd, base, 1) != 1 || base[0] != 'W' ||
        os_close((int)fd) != 0) {
        os_puts("[verify] syscall swap-in FAILED\n");
        return 1;
    }
    base[0] = 1;
    os_puts("[verify] syscall copy into swapped heap ok\n");
#endif
    for (int i = 0; i < PAGES; i++) {
        if (base[i * 4096] != (char)(i + 1)) {
            bad++;
        }
    }

    if (bad != 0) {
        os_puts("faulttest: data mismatch\n");
    } else {
        os_puts("faulttest: demand paging and swap ok\n");
    }
    return 0;
}
