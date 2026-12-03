#include "mm/elf.h"

#include "memory/memory.h"
#include "mm/vm.h"
#include "proc/user.h"

static uint64_t field(const uint8_t *p, unsigned bytes)
{
    uint64_t x = 0;
    while (bytes) {
        x = (x << 8) | p[--bytes];
    }
    return x;
}

int elf_parse(const void *image, uint64_t bytes, struct elf_layout *layout)
{
    const uint8_t *p = image;
#ifdef PLATFORM_ZYNQ
    const unsigned cls = 1, hdrsize = 52, phsize = 32, machine = 40, word = 4;
#else
    const unsigned cls = 2, hdrsize = 64, phsize = 56, machine = 243, word = 8;
#endif
    if (!p || bytes < hdrsize || field(p, 4) != 0x464c457f ||
        p[4] != cls || p[5] != 1 || p[6] != 1 ||
        field(p + 16, 2) != 2 || field(p + 18, 2) != machine ||
        field(p + 20, 4) != 1 || field(p + hdrsize - 12, 2) != hdrsize ||
        field(p + hdrsize - 10, 2) != phsize) {
        return -1;
    }

    uint64_t phoff = field(p + 24 + word, word);
    unsigned nph = (unsigned)field(p + hdrsize - 8, 2);
    if (phoff < hdrsize || phoff > bytes || !nph || nph > 32 ||
        (uint64_t)nph * phsize > bytes - phoff) {
        return -1;
    }
    layout->entry = field(p + 24, word);
    layout->n = 0;
    int valid_entry = 0;
    if (layout->entry & (cls == 1 ? 3u : 1u)) return -1;

    for (unsigned i = 0; i < nph; ++i) {
        const uint8_t *ph = p + phoff + (uint64_t)i * phsize;
        unsigned type = (unsigned)field(ph, 4);
        if (type == 2 || type == 3) return -1; /* dynamic linker not supported */
        if (type != 1) continue;
        unsigned flags = (unsigned)field(ph + (cls == 1 ? 24 : 4), 4);
        unsigned base = cls == 1 ? 4 : 8;
        uint64_t off = field(ph + base, word);
        uint64_t va = field(ph + base + word, word);
        uint64_t filesz = field(ph + base + 3 * word, word);
        uint64_t memsz = field(ph + base + 4 * word, word);
        uint64_t align = field(ph + (cls == 1 ? 28 : 48), word);
        if (!memsz && !filesz) continue;
        if (layout->n == ELF_LOAD_MAX || !memsz || filesz > memsz ||
            off > bytes || filesz > bytes - off ||
            va < USER_BASE || va >= USER_HEAP_BASE || memsz > USER_HEAP_BASE - va ||
            !(flags & 4u) || (flags & 3u) == 3u ||
            (va & (PAGE_SIZE - 1)) != (off & (PAGE_SIZE - 1)) ||
            (align > 1 && ((align & (align - 1)) || ((va ^ off) & (align - 1))))) {
            return -1;
        }
        uint64_t first = va & ~(PAGE_SIZE - 1);
        uint64_t end = (va + memsz + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        for (unsigned j = 0; j < layout->n; ++j) {
            const struct elf_segment *s = &layout->segments[j];
            uint64_t a = s->va & ~(PAGE_SIZE - 1);
            uint64_t b = (s->va + s->memsz + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
            if (first < b && a < end) return -1;
        }
        unsigned perm = VM_USER | VM_READ | ((flags & 1u) ? VM_EXEC : 0) |
                        ((flags & 2u) ? VM_WRITE : 0);
        if ((perm & VM_EXEC) && layout->entry >= va && layout->entry - va < filesz) {
            valid_entry = 1;
        }
        layout->segments[layout->n++] = (struct elf_segment){va, memsz, filesz, off, perm};
    }
    return valid_entry ? 0 : -1;
}
