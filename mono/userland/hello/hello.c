#include "userland/lib.h"

static volatile unsigned check_bss;
static volatile unsigned check_data = 17;

int main(int argc, const char *const *argv)
{
    if (check_bss != 0 || check_data != 17) {
        os_puts("[elf] initialized data or BSS FAILED\n");
        return 1;
    }
    check_bss = 3;
    check_data = 19;
    os_puts("hello from user\n");
    if (argc == 2 && argv[2] == 0 && os_strcmp(argv[0], "/bin/hello") == 0 &&
        os_strcmp(argv[1], "argv-test") == 0) {
        os_puts("[elf] file executable received argv and writable data\n");
        return 29;
    }
    return 0;
}
