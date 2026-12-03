#ifndef KERNEL_MM_UACCESS_H
#define KERNEL_MM_UACCESS_H

#include <stdint.h>

int user_range_valid(uint64_t va, uint64_t len);
int vm_check_access(uint64_t pt, uint64_t va, uint64_t len, unsigned access);
int copy_from_user(uint64_t pt, void *dst, uint64_t src, uint64_t len);
int copy_to_user(uint64_t pt, uint64_t dst, const void *src, uint64_t len);
int copy_string_from_user(uint64_t pt, char *dst, uint64_t src, uint64_t max);

#endif
