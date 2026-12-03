#ifndef MONO_ELF_H
#define MONO_ELF_H

#include <stdint.h>

#define ELF_LOAD_MAX 8
#define EXEC_ARG_MAX 8
#define EXEC_ARG_BYTES 96

struct elf_segment {
    uint64_t va, memsz, filesz, offset;
    unsigned perm;
};
struct elf_layout {
    uint64_t entry;
    unsigned n;
    struct elf_segment segments[ELF_LOAD_MAX];
};

int elf_parse(const void *image, uint64_t bytes, struct elf_layout *layout);

#endif
