/* Minimal ELF64 dynamic loader for hosted Linux/x86-64.
 *
 * The loader works from a caller-supplied memory image, so it never needs a
 * file descriptor. It reserves an address range, copies every PT_LOAD segment
 * into it, applies RELA relocations, and finally applies the per-page union of
 * the segment protections (which keeps overlapping segments and BSS correct).
 *
 * Deliberately out of scope for this slice: TLS, symbol versioning, lazy PLT
 * binding, RELRO, audit/preinit arrays, and ifunc resolution.
 */
#define _GNU_SOURCE 1

#include "wand_elf.h"

#include <elf.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define WAND_ELF_FALLBACK_PAGE 4096u
#define WAND_ELF_UNRESOLVED_MAX 256u

typedef struct {
    uint64_t vaddr;
    uint64_t memsz;
    uint64_t filesz;
    uint64_t offset;
    uint32_t flags;
    uint64_t align;
} LoadSegment;

/* Internal, non-owning parse result. Pointers refer to the caller's image. */
typedef struct {
    const uint8_t* image;
    size_t size;
    const Elf64_Ehdr* eh;
    const Elf64_Phdr* phdrs;
    size_t phnum;
    const Elf64_Phdr* dyn_phdr;
    const Elf64_Phdr* interp_phdr;
    const Elf64_Dyn* dyn;
    size_t dyn_count;
    size_t load_count;
    uint64_t min_vaddr;
    uint64_t max_vaddr;
    size_t span;

    const char* strtab;
    uint64_t strtab_vaddr;
    uint64_t strsz;
    uint64_t symtab;
    uint64_t hash;
    uint64_t gnu_hash;
    uint32_t hash_nbucket;
    uint32_t hash_nchain;
    uint64_t gnu_nbuckets;
    uint64_t gnu_symoffset;
    uint64_t gnu_bloom_size;
    uint64_t gnu_sym_count;
    uint64_t rela;
    uint64_t relasz;
    uint64_t relaent;
    uint64_t jmprel;
    uint64_t pltrelsz;
    uint64_t init_array;
    uint64_t init_arraysz;
    uint64_t fini_array;
    uint64_t fini_arraysz;
    uint64_t flags_1;
    const char* soname;
    size_t needed_count;
} Parsed;

struct WandElfModule {
    uintptr_t bias;
    void* reserved;
    size_t span;
    uint64_t min_vaddr;
    uint64_t max_vaddr;
    uint64_t entry;

    LoadSegment* segments;
    size_t segment_count;

    uint64_t strtab;
    uint64_t strsz;
    uint64_t symtab;
    uint64_t hash;
    uint64_t gnu_hash;
    uint32_t hash_nbucket;
    uint32_t hash_nchain;
    uint64_t gnu_nbuckets;
    uint64_t gnu_symoffset;
    uint64_t gnu_bloom_size;
    uint64_t gnu_sym_count;
    uint64_t sym_count;

    uint64_t rela;
    uint64_t relasz;
    uint64_t jmprel;
    uint64_t pltrelsz;
    uint64_t init_array;
    uint64_t init_arraysz;
    uint64_t fini_array;
    uint64_t fini_arraysz;
    uint32_t flags_1;

    char* soname;
    char* interpreter;
    char** needed;
    size_t needed_count;

    WandElfOptions options;
    char unresolved[WAND_ELF_UNRESOLVED_MAX];
};

/* ------------------------------------------------------------------ */
/* Small integer helpers                                               */
/* ------------------------------------------------------------------ */

static int u64_add(uint64_t a, uint64_t b, uint64_t* out) {
    if (a > UINT64_MAX - b) return 0;
    *out = a + b;
    return 1;
}

static int u64_mul(uint64_t a, uint64_t b, uint64_t* out) {
    if (a != 0 && b > UINT64_MAX / a) return 0;
    *out = a * b;
    return 1;
}

static size_t page_size(void) {
    long value = sysconf(_SC_PAGESIZE);
    if (value <= 0) return WAND_ELF_FALLBACK_PAGE;
    return (size_t)value;
}

static uint64_t align_down(uint64_t value, uint64_t alignment) {
    return value & ~(alignment - 1u);
}

static int align_up(uint64_t value, uint64_t alignment, uint64_t* out) {
    uint64_t mask = alignment - 1u;
    if (value > UINT64_MAX - mask) return 0;
    *out = (value + mask) & ~mask;
    return 1;
}

static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static char* dup_cstr(const char* s) {
    size_t n = strlen(s) + 1u;
    char* copy = (char*)malloc(n);
    if (copy) memcpy(copy, s, n);
    return copy;
}

/* ------------------------------------------------------------------ */
/* Parsing and validation                                             */
/* ------------------------------------------------------------------ */

/* Return the file-backed bytes starting at `vaddr` and the number of bytes
 * available until the end of the containing PT_LOAD's file image. */
static const uint8_t* file_span(const Parsed* p, uint64_t vaddr,
                               uint64_t* out_avail) {
    for (size_t i = 0; i < p->phnum; i++) {
        const Elf64_Phdr* ph = &p->phdrs[i];
        if (ph->p_type != PT_LOAD) continue;
        if (vaddr >= ph->p_vaddr && vaddr - ph->p_vaddr < ph->p_filesz) {
            uint64_t delta = vaddr - ph->p_vaddr;
            if (out_avail) *out_avail = ph->p_filesz - delta;
            return p->image + (size_t)ph->p_offset + (size_t)delta;
        }
    }
    return NULL;
}

static const uint8_t* file_ptr(const Parsed* p, uint64_t vaddr,
                               uint64_t length) {
    uint64_t avail = 0;
    const uint8_t* ptr = file_span(p, vaddr, &avail);
    if (!ptr || length > avail) return NULL;
    return ptr;
}

static int dyn_find(const Parsed* p, Elf64_Sxword tag, uint64_t* out) {
    for (size_t i = 0; i < p->dyn_count; i++) {
        if (p->dyn[i].d_tag == tag) {
            if (out) *out = p->dyn[i].d_un.d_val;
            return 1;
        }
        if (p->dyn[i].d_tag == DT_NULL) break;
    }
    return 0;
}

static size_t dyn_count_tag(const Parsed* p, Elf64_Sxword tag) {
    size_t count = 0;
    for (size_t i = 0; i < p->dyn_count; i++) {
        if (p->dyn[i].d_tag == tag) count++;
        if (p->dyn[i].d_tag == DT_NULL) break;
    }
    return count;
}

static WandElfStatus validate_hash(Parsed* p) {
    uint64_t avail = 0;
    const uint8_t* table = file_span(p, p->hash, &avail);
    if (!table || avail < 8) return WAND_ELF_ERR_BAD_HASH;

    uint32_t nbucket = rd32(table);
    uint32_t nchain = rd32(table + 4);
    if (nbucket == 0 || nchain == 0) return WAND_ELF_ERR_BAD_HASH;

    uint64_t words = 0;
    uint64_t bytes = 0;
    if (!u64_add(2, nbucket, &words) || !u64_add(words, nchain, &words) ||
        !u64_mul(words, 4, &bytes) || bytes > avail) {
        return WAND_ELF_ERR_BAD_HASH;
    }

    for (uint32_t i = 0; i < nbucket; i++) {
        if (rd32(table + 8 + (size_t)i * 4) >= nchain) {
            return WAND_ELF_ERR_BAD_HASH;
        }
    }
    for (uint32_t i = 0; i < nchain; i++) {
        if (rd32(table + 8 + ((size_t)nbucket + i) * 4) >= nchain) {
            return WAND_ELF_ERR_BAD_HASH;
        }
    }

    p->hash_nbucket = nbucket;
    p->hash_nchain = nchain;
    return WAND_ELF_OK;
}

/* Validate the GNU hash header and walk every non-empty bucket once so that
 * export lookup can bound the chain array without a symbol-count tag. */
static WandElfStatus validate_gnu_hash(Parsed* p) {
    uint64_t avail = 0;
    const uint8_t* table = file_span(p, p->gnu_hash, &avail);
    if (!table || avail < 16) return WAND_ELF_ERR_BAD_HASH;

    uint32_t nbuckets = rd32(table);
    uint32_t symoffset = rd32(table + 4);
    uint32_t bloom_size = rd32(table + 8);

    if (nbuckets == 0) return WAND_ELF_ERR_BAD_HASH;

    uint64_t bloom_bytes = 0;
    uint64_t buckets_off = 0;
    uint64_t buckets_bytes = 0;
    uint64_t chain_off = 0;
    if (!u64_mul(bloom_size, sizeof(Elf64_Xword), &bloom_bytes) ||
        !u64_add(16, bloom_bytes, &buckets_off) ||
        !u64_mul(nbuckets, 4, &buckets_bytes) ||
        !u64_add(buckets_off, buckets_bytes, &chain_off) ||
        chain_off > avail) {
        return WAND_ELF_ERR_BAD_HASH;
    }

    uint64_t max_index = symoffset;
    uint64_t budget = (avail - chain_off) / 4 + 1;
    for (uint32_t i = 0; i < nbuckets; i++) {
        uint32_t bucket = rd32(table + buckets_off + (size_t)i * 4);
        if (bucket < symoffset) continue;

        uint64_t index = bucket;
        for (;;) {
            if (budget == 0) return WAND_ELF_ERR_BAD_HASH;
            budget--;
            if (index < symoffset) return WAND_ELF_ERR_BAD_HASH;
            uint64_t chain_index = index - symoffset;
            if (chain_index > (avail - chain_off) / 4) {
                return WAND_ELF_ERR_BAD_HASH;
            }
            uint32_t value = rd32(table + chain_off + (size_t)chain_index * 4);
            if (index + 1 > max_index) max_index = index + 1;
            if (value & 1u) break;
            index++;
        }
    }

    p->gnu_nbuckets = nbuckets;
    p->gnu_symoffset = symoffset;
    p->gnu_bloom_size = bloom_size;
    p->gnu_sym_count = max_index;
    return WAND_ELF_OK;
}

static WandElfStatus validate_array(const Parsed* p, uint64_t addr,
                                    uint64_t size) {
    if (size == 0) return WAND_ELF_OK;
    if (addr == 0) return WAND_ELF_ERR_BAD_DYNAMIC;
    if (size % sizeof(uint64_t) != 0) return WAND_ELF_ERR_BAD_DYNAMIC;
    if (!file_ptr(p, addr, size)) return WAND_ELF_ERR_BAD_DYNAMIC;
    return WAND_ELF_OK;
}

static WandElfStatus parse_dynamic(Parsed* p) {
    if (!p->dyn_phdr) return WAND_ELF_OK;

    if (p->dyn_phdr->p_filesz % sizeof(Elf64_Dyn) != 0) {
        return WAND_ELF_ERR_BAD_DYNAMIC;
    }
    p->dyn = (const Elf64_Dyn*)(p->image + (size_t)p->dyn_phdr->p_offset);
    size_t entries = (size_t)(p->dyn_phdr->p_filesz / sizeof(Elf64_Dyn));
    if (entries == 0) return WAND_ELF_ERR_BAD_DYNAMIC;

    size_t null_at = entries;
    for (size_t i = 0; i < entries; i++) {
        if (p->dyn[i].d_tag == DT_NULL) {
            null_at = i;
            break;
        }
    }
    if (null_at == entries) return WAND_ELF_ERR_BAD_DYNAMIC;
    p->dyn_count = null_at + 1;

    uint64_t value = 0;
    uint64_t strtab = 0;
    uint64_t strsz = 0;
    if (dyn_find(p, DT_STRTAB, &strtab)) {
        uint64_t avail = 0;
        const uint8_t* str = file_span(p, strtab, &avail);
        if (!str) return WAND_ELF_ERR_BAD_STRTAB;
        if (dyn_find(p, DT_STRSZ, &strsz)) {
            if (strsz == 0 || strsz > avail) return WAND_ELF_ERR_BAD_STRTAB;
        } else {
            strsz = avail;
        }
        p->strtab = (const char*)str;
        p->strtab_vaddr = strtab;
        p->strsz = strsz;
    } else if (dyn_find(p, DT_STRSZ, &value) && value != 0) {
        return WAND_ELF_ERR_BAD_STRTAB;
    }

    if (dyn_find(p, DT_NEEDED, &value) || dyn_count_tag(p, DT_NEEDED) > 0) {
        if (!p->strtab) return WAND_ELF_ERR_BAD_STRTAB;
    }
    for (size_t i = 0; i < p->dyn_count; i++) {
        if (p->dyn[i].d_tag == DT_NULL) break;
        if (p->dyn[i].d_tag != DT_NEEDED) continue;
        uint64_t off = p->dyn[i].d_un.d_val;
        if (off >= p->strsz) return WAND_ELF_ERR_BAD_STRTAB;
        if (memchr(p->strtab + off, 0, (size_t)(p->strsz - off)) == NULL) {
            return WAND_ELF_ERR_BAD_STRTAB;
        }
        p->needed_count++;
    }

    if (dyn_find(p, DT_SONAME, &value)) {
        if (!p->strtab || value >= p->strsz) return WAND_ELF_ERR_BAD_STRTAB;
        if (memchr(p->strtab + value, 0,
                   (size_t)(p->strsz - value)) == NULL) {
            return WAND_ELF_ERR_BAD_STRTAB;
        }
        p->soname = p->strtab + value;
    }

    if (dyn_find(p, DT_SYMTAB, &value)) {
        p->symtab = value;
        if (p->symtab == 0 ||
            !file_ptr(p, p->symtab, sizeof(Elf64_Sym))) {
            return WAND_ELF_ERR_BAD_SYMTAB;
        }
        if (!p->strtab) return WAND_ELF_ERR_BAD_STRTAB;
    }

    if (dyn_find(p, DT_HASH, &value)) {
        p->hash = value;
        if (p->hash == 0) return WAND_ELF_ERR_BAD_HASH;
        WandElfStatus status = validate_hash(p);
        if (status != WAND_ELF_OK) return status;
    }
    if (dyn_find(p, DT_GNU_HASH, &value)) {
        p->gnu_hash = value;
        if (p->gnu_hash == 0) return WAND_ELF_ERR_BAD_HASH;
        WandElfStatus status = validate_gnu_hash(p);
        if (status != WAND_ELF_OK) return status;
    }
    if ((p->hash != 0 || p->gnu_hash != 0) && p->symtab == 0) {
        return WAND_ELF_ERR_BAD_SYMTAB;
    }

    uint64_t symbol_count = p->hash_nchain;
    if (p->gnu_sym_count > symbol_count) symbol_count = p->gnu_sym_count;
    if (symbol_count != 0) {
        uint64_t bytes = 0;
        if (!u64_mul(symbol_count, sizeof(Elf64_Sym), &bytes)) {
            return WAND_ELF_ERR_BAD_SYMTAB;
        }
        if (!p->symtab || !file_ptr(p, p->symtab, bytes)) {
            return WAND_ELF_ERR_BAD_SYMTAB;
        }
    }

    if (dyn_find(p, DT_RELA, &value)) p->rela = value;
    if (dyn_find(p, DT_RELASZ, &value)) p->relasz = value;
    if (dyn_find(p, DT_RELAENT, &value)) p->relaent = value;
    if (dyn_find(p, DT_REL, &value) && value != 0) {
        return WAND_ELF_ERR_UNSUPPORTED_RELOCATION;
    }
    if (dyn_find(p, DT_RELSZ, &value) && value != 0) {
        return WAND_ELF_ERR_UNSUPPORTED_RELOCATION;
    }
    if (p->rela != 0 || p->relasz != 0) {
        if (p->rela == 0 || p->relasz == 0) return WAND_ELF_ERR_BAD_RELA;
        if (p->relaent == 0) p->relaent = sizeof(Elf64_Rela);
        if (p->relaent != sizeof(Elf64_Rela) ||
            p->relasz % p->relaent != 0 ||
            !file_ptr(p, p->rela, p->relasz)) {
            return WAND_ELF_ERR_BAD_RELA;
        }
    }

    uint64_t pltrel = 0;
    if (dyn_find(p, DT_JMPREL, &value)) p->jmprel = value;
    if (dyn_find(p, DT_PLTRELSZ, &value)) p->pltrelsz = value;
    if (dyn_find(p, DT_PLTREL, &value)) pltrel = value;
    if (p->jmprel != 0 || p->pltrelsz != 0) {
        if (p->jmprel == 0 || p->pltrelsz == 0) {
            return WAND_ELF_ERR_BAD_RELA;
        }
        if (pltrel != DT_RELA) return WAND_ELF_ERR_BAD_RELA;
        if (p->pltrelsz % sizeof(Elf64_Rela) != 0 ||
            !file_ptr(p, p->jmprel, p->pltrelsz)) {
            return WAND_ELF_ERR_BAD_RELA;
        }
    }

    if (dyn_find(p, DT_INIT_ARRAY, &value)) p->init_array = value;
    if (dyn_find(p, DT_INIT_ARRAYSZ, &value)) p->init_arraysz = value;
    WandElfStatus status = validate_array(p, p->init_array, p->init_arraysz);
    if (status != WAND_ELF_OK) return status;

    if (dyn_find(p, DT_FINI_ARRAY, &value)) p->fini_array = value;
    if (dyn_find(p, DT_FINI_ARRAYSZ, &value)) p->fini_arraysz = value;
    status = validate_array(p, p->fini_array, p->fini_arraysz);
    if (status != WAND_ELF_OK) return status;

    if (dyn_find(p, DT_FLAGS_1, &value)) p->flags_1 = value;
    return WAND_ELF_OK;
}

static WandElfStatus parse_elf(const void* image, size_t size, Parsed* p) {
    if (!image || !p) return WAND_ELF_ERR_INVALID_ARGUMENT;
    memset(p, 0, sizeof(*p));
    p->image = (const uint8_t*)image;
    p->size = size;

    if (size < sizeof(Elf64_Ehdr)) return WAND_ELF_ERR_TRUNCATED;
    const Elf64_Ehdr* eh = (const Elf64_Ehdr*)image;
    p->eh = eh;

    if (eh->e_ident[EI_MAG0] != ELFMAG0 ||
        eh->e_ident[EI_MAG1] != ELFMAG1 ||
        eh->e_ident[EI_MAG2] != ELFMAG2 ||
        eh->e_ident[EI_MAG3] != ELFMAG3) {
        return WAND_ELF_ERR_BAD_MAGIC;
    }
    if (eh->e_ident[EI_CLASS] != ELFCLASS64) {
        return WAND_ELF_ERR_NOT_ELF64;
    }
    if (eh->e_ident[EI_DATA] != ELFDATA2LSB) {
        return WAND_ELF_ERR_BAD_ENDIAN;
    }
    if (eh->e_ident[EI_VERSION] != EV_CURRENT ||
        eh->e_version != EV_CURRENT) {
        return WAND_ELF_ERR_BAD_VERSION;
    }
    if (eh->e_type != ET_DYN && eh->e_type != ET_EXEC) {
        return WAND_ELF_ERR_BAD_TYPE;
    }
    if (eh->e_machine != EM_X86_64) {
        return WAND_ELF_ERR_BAD_MACHINE;
    }
    if (eh->e_ehsize < sizeof(Elf64_Ehdr)) {
        return WAND_ELF_ERR_BAD_HEADER;
    }
    if (eh->e_phentsize != sizeof(Elf64_Phdr) || eh->e_phnum == 0) {
        return WAND_ELF_ERR_BAD_PROGRAM_HEADER;
    }

    uint64_t ph_bytes = 0;
    uint64_t ph_end = 0;
    if (!u64_mul(eh->e_phnum, sizeof(Elf64_Phdr), &ph_bytes) ||
        !u64_add(eh->e_phoff, ph_bytes, &ph_end) ||
        ph_end > (uint64_t)size) {
        return WAND_ELF_ERR_TRUNCATED;
    }

    p->phdrs = (const Elf64_Phdr*)(p->image + (size_t)eh->e_phoff);
    p->phnum = eh->e_phnum;
    const size_t page = page_size();
    uint64_t min_vaddr = UINT64_MAX;
    uint64_t max_vaddr = 0;

    for (size_t i = 0; i < p->phnum; i++) {
        const Elf64_Phdr* ph = &p->phdrs[i];

        if (ph->p_type == PT_LOAD) {
            if (ph->p_filesz > ph->p_memsz) {
                return WAND_ELF_ERR_SEGMENT_BOUNDS;
            }
            if (ph->p_offset > (uint64_t)size ||
                ph->p_filesz > (uint64_t)size - ph->p_offset) {
                return WAND_ELF_ERR_SEGMENT_BOUNDS;
            }
            uint64_t vend = 0;
            if (!u64_add(ph->p_vaddr, ph->p_memsz, &vend)) {
                return WAND_ELF_ERR_SEGMENT_BOUNDS;
            }
            if (ph->p_align > 1) {
                if ((ph->p_align & (ph->p_align - 1u)) != 0 ||
                    (ph->p_vaddr % ph->p_align) !=
                        (ph->p_offset % ph->p_align)) {
                    return WAND_ELF_ERR_BAD_PROGRAM_HEADER;
                }
            }
            uint64_t start = align_down(ph->p_vaddr, page);
            uint64_t end = 0;
            if (!align_up(vend, page, &end)) {
                return WAND_ELF_ERR_SEGMENT_BOUNDS;
            }
            if (start < min_vaddr) min_vaddr = start;
            if (end > max_vaddr) max_vaddr = end;
            p->load_count++;
        } else if (ph->p_type == PT_DYNAMIC) {
            if (ph->p_offset > (uint64_t)size ||
                ph->p_filesz > (uint64_t)size - ph->p_offset) {
                return WAND_ELF_ERR_SEGMENT_BOUNDS;
            }
            if (!p->dyn_phdr) p->dyn_phdr = ph;
        } else if (ph->p_type == PT_INTERP) {
            if (ph->p_offset > (uint64_t)size ||
                ph->p_filesz > (uint64_t)size - ph->p_offset) {
                return WAND_ELF_ERR_SEGMENT_BOUNDS;
            }
            if (ph->p_filesz == 0 ||
                memchr(p->image + ph->p_offset, 0,
                       (size_t)ph->p_filesz) == NULL) {
                return WAND_ELF_ERR_BAD_PROGRAM_HEADER;
            }
            if (!p->interp_phdr) p->interp_phdr = ph;
        }
    }

    if (p->load_count == 0 || max_vaddr <= min_vaddr) {
        return WAND_ELF_ERR_NO_LOAD_SEGMENT;
    }
    p->min_vaddr = min_vaddr;
    p->max_vaddr = max_vaddr;
    uint64_t span = max_vaddr - min_vaddr;
    if (span > (uint64_t)SIZE_MAX) return WAND_ELF_ERR_SEGMENT_BOUNDS;
    p->span = (size_t)span;

    return parse_dynamic(p);
}

/* ------------------------------------------------------------------ */
/* Inspection                                                         */
/* ------------------------------------------------------------------ */

WandElfStatus wand_elf_inspect(const void* image, size_t size,
                               WandElfInfo* out_info) {
    if (!image || !out_info) return WAND_ELF_ERR_INVALID_ARGUMENT;
    memset(out_info, 0, sizeof(*out_info));

    Parsed parsed;
    WandElfStatus status = parse_elf(image, size, &parsed);
    if (status != WAND_ELF_OK) return status;

    out_info->type = parsed.eh->e_type;
    out_info->machine = parsed.eh->e_machine;
    out_info->entry = parsed.eh->e_entry;
    out_info->min_vaddr = parsed.min_vaddr;
    out_info->max_vaddr = parsed.max_vaddr;
    out_info->image_size = parsed.span;
    out_info->load_segment_count = parsed.load_count;
    out_info->has_dynamic = parsed.dyn_phdr != NULL;
    out_info->has_interp = parsed.interp_phdr != NULL;
    if (parsed.interp_phdr) {
        out_info->interpreter = (const char*)(parsed.image +
                                             parsed.interp_phdr->p_offset);
    }
    out_info->soname = parsed.soname;
    out_info->needed_count = parsed.needed_count;
    out_info->flags_1 = (uint32_t)parsed.flags_1;
    return WAND_ELF_OK;
}

/* ------------------------------------------------------------------ */
/* Mapping helpers                                                    */
/* ------------------------------------------------------------------ */

static void* module_ptr(const WandElfModule* m, uint64_t vaddr,
                        uint64_t length) {
    if (vaddr > (uint64_t)UINTPTR_MAX - m->bias) return NULL;
    for (size_t i = 0; i < m->segment_count; i++) {
        const LoadSegment* seg = &m->segments[i];
        if (vaddr >= seg->vaddr && vaddr - seg->vaddr <= seg->memsz &&
            length <= seg->memsz - (vaddr - seg->vaddr)) {
            return (void*)(m->bias + (uintptr_t)vaddr);
        }
    }
    return NULL;
}

static const char* module_str(const WandElfModule* m, uint64_t offset) {
    if (m->strtab == 0 || offset >= m->strsz) return NULL;
    const char* str = (const char*)module_ptr(m, m->strtab + offset, 1);
    if (!str) return NULL;
    if (memchr(str, 0, (size_t)(m->strsz - offset)) == NULL) return NULL;
    return str;
}

static const Elf64_Sym* module_sym(const WandElfModule* m, uint64_t index) {
    if (index >= m->sym_count) return NULL;
    uint64_t offset = 0;
    uint64_t address = 0;
    if (!u64_mul(index, sizeof(Elf64_Sym), &offset) ||
        !u64_add(m->symtab, offset, &address)) {
        return NULL;
    }
    return (const Elf64_Sym*)module_ptr(m, address, sizeof(Elf64_Sym));
}

static uint64_t compute_sym_count(const WandElfModule* m) {
    uint64_t count = m->hash_nchain;
    if (m->gnu_sym_count > count) count = m->gnu_sym_count;
    if (count != 0) return count;
    if (m->symtab == 0) return 0;
    for (size_t i = 0; i < m->segment_count; i++) {
        const LoadSegment* seg = &m->segments[i];
        if (m->symtab >= seg->vaddr && m->symtab - seg->vaddr < seg->memsz) {
            uint64_t avail = seg->memsz - (m->symtab - seg->vaddr);
            return avail / sizeof(Elf64_Sym);
        }
    }
    return 0;
}

static int prot_for_flags(uint32_t flags) {
    int prot = 0;
    if (flags & PF_R) prot |= PROT_READ;
    if (flags & PF_W) prot |= PROT_WRITE;
    if (flags & PF_X) prot |= PROT_EXEC;
    return prot;
}

static uint32_t page_flags(const WandElfModule* m, size_t page_index,
                          size_t page) {
    uint64_t start = m->min_vaddr + (uint64_t)page_index * page;
    uint64_t end = start + page;
    uint32_t flags = 0;
    for (size_t i = 0; i < m->segment_count; i++) {
        const LoadSegment* seg = &m->segments[i];
        uint64_t seg_end = seg->vaddr + seg->memsz;
        if (seg->vaddr < end && seg_end > start) flags |= seg->flags;
    }
    return flags;
}

static WandElfStatus protect_image(WandElfModule* m) {
    size_t page = page_size();
    size_t pages = m->span / page;
    for (size_t i = 0; i < pages;) {
        int prot = prot_for_flags(page_flags(m, i, page));
        size_t j = i + 1;
        while (j < pages &&
               prot_for_flags(page_flags(m, j, page)) == prot) {
            j++;
        }
        void* address = (void*)((uintptr_t)m->reserved + i * page);
        if (mprotect(address, (j - i) * page, prot) != 0) {
            return WAND_ELF_ERR_MPROTECT;
        }
        i = j;
    }
    return WAND_ELF_OK;
}

static void* reserve_range(uintptr_t address, size_t length) {
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    void* hint = NULL;
    if (address != 0) {
        hint = (void*)address;
#ifdef MAP_FIXED_NOREPLACE
        flags |= MAP_FIXED_NOREPLACE;
#endif
    }
    void* result = mmap(hint, length, PROT_NONE, flags, -1, 0);
    if (result == MAP_FAILED) return MAP_FAILED;
    if (address != 0 && (uintptr_t)result != address) {
        munmap(result, length);
        return MAP_FAILED;
    }
    return result;
}

/* ------------------------------------------------------------------ */
/* Relocation                                                         */
/* ------------------------------------------------------------------ */

static void set_unresolved(WandElfModule* m, const char* name) {
    size_t n = strlen(name);
    if (n >= sizeof(m->unresolved)) n = sizeof(m->unresolved) - 1u;
    memcpy(m->unresolved, name, n);
    m->unresolved[n] = '\0';
}

static WandElfStatus resolve_symbol(WandElfModule* m, uint32_t index,
                                    uint64_t* out_address) {
    if (index == 0) {
        *out_address = 0;
        return WAND_ELF_OK;
    }
    const Elf64_Sym* sym = module_sym(m, index);
    if (!sym) return WAND_ELF_ERR_BAD_RELOCATION;

    if (sym->st_shndx != SHN_UNDEF) {
        if (sym->st_shndx == SHN_ABS) {
            *out_address = sym->st_value;
        } else {
            if (sym->st_value > (uint64_t)UINTPTR_MAX - m->bias) {
                return WAND_ELF_ERR_BAD_RELOCATION;
            }
            *out_address = (uint64_t)m->bias + sym->st_value;
        }
        return WAND_ELF_OK;
    }

    const char* name = module_str(m, sym->st_name);
    if (!name) return WAND_ELF_ERR_BAD_RELOCATION;
    if (m->options.resolve) {
        void* resolved = m->options.resolve(name, m->options.ctx);
        if (resolved) {
            *out_address = (uint64_t)(uintptr_t)resolved;
            return WAND_ELF_OK;
        }
    }
    if (ELF64_ST_BIND(sym->st_info) == STB_WEAK) {
        *out_address = 0;
        return WAND_ELF_OK;
    }
    set_unresolved(m, name);
    return WAND_ELF_ERR_UNRESOLVED_SYMBOL;
}

static WandElfStatus apply_rela_table(WandElfModule* m, uint64_t table,
                                      uint64_t size) {
    if (size == 0) return WAND_ELF_OK;
    if (size % sizeof(Elf64_Rela) != 0) return WAND_ELF_ERR_BAD_RELA;

    uint64_t count = size / sizeof(Elf64_Rela);
    for (uint64_t i = 0; i < count; i++) {
        uint64_t offset = 0;
        uint64_t address = 0;
        if (!u64_mul(i, sizeof(Elf64_Rela), &offset) ||
            !u64_add(table, offset, &address)) {
            return WAND_ELF_ERR_BAD_RELA;
        }
        const Elf64_Rela* rela =
            (const Elf64_Rela*)module_ptr(m, address, sizeof(Elf64_Rela));
        if (!rela) return WAND_ELF_ERR_BAD_RELA;

        uint64_t* where =
            (uint64_t*)module_ptr(m, rela->r_offset, sizeof(uint64_t));
        if (!where) return WAND_ELF_ERR_BAD_RELOCATION;

        uint32_t type = (uint32_t)ELF64_R_TYPE(rela->r_info);
        uint32_t sym = (uint32_t)ELF64_R_SYM(rela->r_info);
        switch (type) {
            case R_X86_64_NONE:
                break;
            case R_X86_64_RELATIVE:
                *where = (uint64_t)m->bias + (uint64_t)rela->r_addend;
                break;
            case R_X86_64_GLOB_DAT:
            case R_X86_64_JUMP_SLOT: {
                uint64_t resolved = 0;
                WandElfStatus status = resolve_symbol(m, sym, &resolved);
                if (status != WAND_ELF_OK) return status;
                *where = resolved;
                break;
            }
            case R_X86_64_64: {
                uint64_t resolved = 0;
                WandElfStatus status = resolve_symbol(m, sym, &resolved);
                if (status != WAND_ELF_OK) return status;
                *where = resolved + (uint64_t)rela->r_addend;
                break;
            }
            default:
                return WAND_ELF_ERR_UNSUPPORTED_RELOCATION;
        }
    }
    return WAND_ELF_OK;
}

static WandElfStatus relocate_all(WandElfModule* m) {
    WandElfStatus status = apply_rela_table(m, m->rela, m->relasz);
    if (status != WAND_ELF_OK) return status;

    if (m->jmprel != 0 && m->pltrelsz != 0) {
        int contained = 0;
        if (m->jmprel >= m->rela &&
            m->jmprel - m->rela <= m->relasz &&
            m->pltrelsz <= m->relasz - (m->jmprel - m->rela)) {
            contained = 1;
        }
        if (!contained) {
            return apply_rela_table(m, m->jmprel, m->pltrelsz);
        }
    }
    return WAND_ELF_OK;
}

/* ------------------------------------------------------------------ */
/* Module lifetime                                                    */
/* ------------------------------------------------------------------ */

static void free_module(WandElfModule* m) {
    if (!m) return;
    if (m->reserved && m->span) munmap(m->reserved, m->span);
    for (size_t i = 0; i < m->needed_count; i++) free(m->needed[i]);
    free(m->needed);
    free(m->soname);
    free(m->interpreter);
    free(m->segments);
    free(m);
}

static WandElfStatus copy_module_strings(WandElfModule* m, const Parsed* p) {
    if (p->soname) {
        m->soname = dup_cstr(p->soname);
        if (!m->soname) return WAND_ELF_ERR_OUT_OF_MEMORY;
    }
    if (p->needed_count != 0) {
        m->needed = (char**)calloc(p->needed_count, sizeof(char*));
        if (!m->needed) return WAND_ELF_ERR_OUT_OF_MEMORY;
        m->needed_count = p->needed_count;
        size_t index = 0;
        for (size_t i = 0; i < p->dyn_count; i++) {
            if (p->dyn[i].d_tag == DT_NULL) break;
            if (p->dyn[i].d_tag != DT_NEEDED) continue;
            const char* name = p->strtab + p->dyn[i].d_un.d_val;
            char* copy = dup_cstr(name);
            if (!copy) return WAND_ELF_ERR_OUT_OF_MEMORY;
            m->needed[index++] = copy;
        }
    }
    if (p->interp_phdr) {
        m->interpreter = dup_cstr(
            (const char*)(p->image + (size_t)p->interp_phdr->p_offset));
        if (!m->interpreter) return WAND_ELF_ERR_OUT_OF_MEMORY;
    }
    return WAND_ELF_OK;
}

WandElfStatus wand_elf_open(const void* image, size_t size,
                           const WandElfOptions* options, uintptr_t base,
                           WandElfModule** out_module) {
    if (!image || !out_module) return WAND_ELF_ERR_INVALID_ARGUMENT;
    *out_module = NULL;

    Parsed parsed;
    WandElfStatus status = parse_elf(image, size, &parsed);
    if (status != WAND_ELF_OK) return status;
    if (parsed.eh->e_type != ET_DYN) return WAND_ELF_ERR_NOT_DYN;

    const size_t page = page_size();
    if (base != 0 && base % page != 0) return WAND_ELF_ERR_BAD_BASE;

    uintptr_t start = 0;
    if (base != 0) {
        if (parsed.min_vaddr > (uint64_t)UINTPTR_MAX - base) {
            return WAND_ELF_ERR_BAD_BASE;
        }
        start = base + (uintptr_t)parsed.min_vaddr;
    }

    void* reserved = reserve_range(start, parsed.span);
    if (reserved == MAP_FAILED) return WAND_ELF_ERR_MMAP;

    uintptr_t bias = 0;
    if (base != 0) {
        bias = base;
    } else {
        if ((uintptr_t)reserved < (uintptr_t)parsed.min_vaddr) {
            munmap(reserved, parsed.span);
            return WAND_ELF_ERR_BAD_BASE;
        }
        bias = (uintptr_t)reserved - (uintptr_t)parsed.min_vaddr;
    }

    void* writable = mmap(reserved, parsed.span, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (writable == MAP_FAILED || writable != reserved) {
        if (writable != MAP_FAILED && writable != reserved) {
            munmap(writable, parsed.span);
        }
        munmap(reserved, parsed.span);
        return WAND_ELF_ERR_MMAP;
    }

    for (size_t i = 0; i < parsed.phnum; i++) {
        const Elf64_Phdr* ph = &parsed.phdrs[i];
        if (ph->p_type != PT_LOAD) continue;
        if (ph->p_vaddr > (uint64_t)UINTPTR_MAX - bias) {
            munmap(reserved, parsed.span);
            return WAND_ELF_ERR_BAD_BASE;
        }
        uint8_t* destination =
            (uint8_t*)(bias + (uintptr_t)ph->p_vaddr);
        memcpy(destination, parsed.image + (size_t)ph->p_offset,
               (size_t)ph->p_filesz);
        if (ph->p_memsz > ph->p_filesz) {
            memset(destination + ph->p_filesz, 0,
                   (size_t)(ph->p_memsz - ph->p_filesz));
        }
    }

    WandElfModule* module = (WandElfModule*)calloc(1, sizeof(*module));
    if (!module) {
        munmap(reserved, parsed.span);
        return WAND_ELF_ERR_OUT_OF_MEMORY;
    }
    module->reserved = reserved;
    module->span = parsed.span;
    module->bias = bias;
    module->min_vaddr = parsed.min_vaddr;
    module->max_vaddr = parsed.max_vaddr;
    module->entry = parsed.eh->e_entry;
    module->strtab = parsed.strtab_vaddr;
    module->strsz = parsed.strsz;
    module->symtab = parsed.symtab;
    module->hash = parsed.hash;
    module->gnu_hash = parsed.gnu_hash;
    module->hash_nbucket = parsed.hash_nbucket;
    module->hash_nchain = parsed.hash_nchain;
    module->gnu_nbuckets = parsed.gnu_nbuckets;
    module->gnu_symoffset = parsed.gnu_symoffset;
    module->gnu_bloom_size = parsed.gnu_bloom_size;
    module->gnu_sym_count = parsed.gnu_sym_count;
    module->rela = parsed.rela;
    module->relasz = parsed.relasz;
    module->jmprel = parsed.jmprel;
    module->pltrelsz = parsed.pltrelsz;
    module->init_array = parsed.init_array;
    module->init_arraysz = parsed.init_arraysz;
    module->fini_array = parsed.fini_array;
    module->fini_arraysz = parsed.fini_arraysz;
    module->flags_1 = (uint32_t)parsed.flags_1;
    if (options) module->options = *options;

    module->segment_count = parsed.load_count;
    module->segments =
        (LoadSegment*)calloc(parsed.load_count, sizeof(LoadSegment));
    if (!module->segments) {
        free_module(module);
        return WAND_ELF_ERR_OUT_OF_MEMORY;
    }
    size_t segment_index = 0;
    for (size_t i = 0; i < parsed.phnum; i++) {
        const Elf64_Phdr* ph = &parsed.phdrs[i];
        if (ph->p_type != PT_LOAD) continue;
        LoadSegment* seg = &module->segments[segment_index++];
        seg->vaddr = ph->p_vaddr;
        seg->memsz = ph->p_memsz;
        seg->filesz = ph->p_filesz;
        seg->offset = ph->p_offset;
        seg->flags = ph->p_flags;
        seg->align = ph->p_align;
    }

    status = copy_module_strings(module, &parsed);
    if (status != WAND_ELF_OK) {
        free_module(module);
        return status;
    }

    module->sym_count = compute_sym_count(module);
    if (module->sym_count != 0) {
        uint64_t bytes = 0;
        if (!u64_mul(module->sym_count, sizeof(Elf64_Sym), &bytes) ||
            !module_ptr(module, module->symtab, bytes)) {
            free_module(module);
            return WAND_ELF_ERR_BAD_SYMTAB;
        }
    }

    status = relocate_all(module);
    if (status != WAND_ELF_OK) {
        free_module(module);
        return status;
    }
    status = protect_image(module);
    if (status != WAND_ELF_OK) {
        free_module(module);
        return status;
    }

    if (module->options.run_init_array) {
        status = wand_elf_run_init(module);
        if (status != WAND_ELF_OK) {
            free_module(module);
            return status;
        }
    }

    *out_module = module;
    return WAND_ELF_OK;
}

/* ------------------------------------------------------------------ */
/* Export lookup                                                      */
/* ------------------------------------------------------------------ */

static uint32_t elf_hash(const char* name) {
    uint32_t hash = 0;
    for (const unsigned char* p = (const unsigned char*)name; *p; p++) {
        hash = (hash << 4) + *p;
        uint32_t high = hash & 0xf0000000u;
        if (high != 0) hash ^= high >> 24;
        hash &= ~high;
    }
    return hash;
}

static uint32_t gnu_hash(const char* name) {
    uint32_t hash = 5381;
    for (const unsigned char* p = (const unsigned char*)name; *p; p++) {
        hash = hash * 33u + *p;
    }
    return hash;
}

static int symbol_is_defined(const WandElfModule* m, uint64_t index,
                             const char* name) {
    const Elf64_Sym* sym = module_sym(m, index);
    if (!sym || sym->st_shndx == SHN_UNDEF) return 0;
    const char* sym_name = module_str(m, sym->st_name);
    return sym_name != NULL && strcmp(sym_name, name) == 0;
}

static uint64_t find_hash_symbol(const WandElfModule* m, const char* name) {
    if (m->hash == 0 || m->hash_nbucket == 0 || m->hash_nchain == 0) {
        return UINT64_MAX;
    }
    uint64_t words = 0;
    uint64_t bytes = 0;
    if (!u64_add(2, m->hash_nbucket, &words) ||
        !u64_add(words, m->hash_nchain, &words) ||
        !u64_mul(words, 4, &bytes)) {
        return UINT64_MAX;
    }
    const uint8_t* table =
        (const uint8_t*)module_ptr(m, m->hash, bytes);
    if (!table) return UINT64_MAX;

    uint32_t bucket =
        rd32(table + 8 +
             (size_t)(elf_hash(name) % m->hash_nbucket) * 4);
    for (uint32_t steps = 0; bucket != 0 && steps < m->hash_nchain;
         steps++) {
        if (bucket >= m->hash_nchain) return UINT64_MAX;
        if (symbol_is_defined(m, bucket, name)) return bucket;
        bucket = rd32(table + 8 +
                      ((size_t)m->hash_nbucket + bucket) * 4);
    }
    return UINT64_MAX;
}

static uint64_t find_gnu_hash_symbol(const WandElfModule* m,
                                     const char* name) {
    if (m->gnu_hash == 0 || m->gnu_nbuckets == 0) return UINT64_MAX;

    uint64_t buckets_off = 0;
    uint64_t buckets_bytes = 0;
    if (!u64_mul(m->gnu_bloom_size, sizeof(Elf64_Xword), &buckets_off) ||
        !u64_add(16, buckets_off, &buckets_off) ||
        !u64_mul(m->gnu_nbuckets, 4, &buckets_bytes)) {
        return UINT64_MAX;
    }
    const uint8_t* buckets =
        (const uint8_t*)module_ptr(m, m->gnu_hash + buckets_off,
                                   buckets_bytes);
    if (!buckets) return UINT64_MAX;

    uint32_t hash = gnu_hash(name);
    uint32_t bucket =
        rd32(buckets + (size_t)(hash % m->gnu_nbuckets) * 4);
    if (bucket < m->gnu_symoffset) return UINT64_MAX;

    uint64_t chain_base = m->gnu_hash + buckets_off + buckets_bytes;
    uint64_t limit = m->gnu_sym_count != 0 ? m->gnu_sym_count : m->sym_count;
    uint64_t index = bucket;
    while (index < limit) {
        if (index < m->gnu_symoffset) return UINT64_MAX;
        uint64_t chain_index = index - m->gnu_symoffset;
        uint64_t offset = 0;
        uint64_t address = 0;
        if (!u64_mul(chain_index, 4, &offset) ||
            !u64_add(chain_base, offset, &address)) {
            return UINT64_MAX;
        }
        const uint8_t* chain =
            (const uint8_t*)module_ptr(m, address, 4);
        if (!chain) return UINT64_MAX;
        uint32_t value = rd32(chain);
        if ((value | 1u) == (hash | 1u) &&
            symbol_is_defined(m, index, name)) {
            return index;
        }
        if (value & 1u) break;
        index++;
    }
    return UINT64_MAX;
}

WandElfStatus wand_elf_get_symbol(WandElfModule* module, const char* name,
                                 void** out_address) {
    if (!module || !name || !out_address) {
        return WAND_ELF_ERR_INVALID_ARGUMENT;
    }
    *out_address = NULL;
    if (module->symtab == 0 || module->strtab == 0) {
        return WAND_ELF_ERR_BAD_SYMTAB;
    }

    uint64_t index = find_hash_symbol(module, name);
    if (index == UINT64_MAX) index = find_gnu_hash_symbol(module, name);
    if (index == UINT64_MAX) {
        for (uint64_t i = 1; i < module->sym_count; i++) {
            if (symbol_is_defined(module, i, name)) {
                index = i;
                break;
            }
        }
    }
    if (index == UINT64_MAX) return WAND_ELF_ERR_SYMBOL_NOT_FOUND;

    const Elf64_Sym* sym = module_sym(module, index);
    if (!sym || sym->st_shndx == SHN_UNDEF) {
        return WAND_ELF_ERR_SYMBOL_NOT_FOUND;
    }
    uint64_t address = sym->st_value;
    if (sym->st_shndx != SHN_ABS) {
        if (address > (uint64_t)UINTPTR_MAX - module->bias) {
            return WAND_ELF_ERR_BAD_RELOCATION;
        }
        address += module->bias;
    }
    *out_address = (void*)(uintptr_t)address;
    return WAND_ELF_OK;
}

/* ------------------------------------------------------------------ */
/* Initialisers and finalisers                                        */
/* ------------------------------------------------------------------ */

static uint64_t array_entry_address(const WandElfModule* m, uint64_t value) {
    uint64_t mapped_low = (uint64_t)m->bias + m->min_vaddr;
    uint64_t mapped_high = (uint64_t)m->bias + m->max_vaddr;
    if (value >= mapped_low && value < mapped_high) return value;
    if (value >= m->min_vaddr && value < m->max_vaddr) {
        return value + m->bias;
    }
    return value;
}

WandElfStatus wand_elf_run_init(WandElfModule* module) {
    if (!module) return WAND_ELF_ERR_INVALID_ARGUMENT;
    if (module->init_arraysz == 0) return WAND_ELF_OK;

    uint64_t count = module->init_arraysz / sizeof(uint64_t);
    for (uint64_t i = 0; i < count; i++) {
        uint64_t offset = 0;
        uint64_t address = 0;
        if (!u64_mul(i, sizeof(uint64_t), &offset) ||
            !u64_add(module->init_array, offset, &address)) {
            return WAND_ELF_ERR_INIT_FAILED;
        }
        const uint64_t* entry =
            (const uint64_t*)module_ptr(module, address, sizeof(uint64_t));
        if (!entry) return WAND_ELF_ERR_INIT_FAILED;
        uint64_t function = array_entry_address(module, *entry);
        if (function == 0) continue;
        void (*callback)(void) = (void (*)(void))(uintptr_t)function;
        callback();
    }
    return WAND_ELF_OK;
}

WandElfStatus wand_elf_run_fini(WandElfModule* module) {
    if (!module) return WAND_ELF_ERR_INVALID_ARGUMENT;
    if (module->fini_arraysz == 0) return WAND_ELF_OK;

    uint64_t count = module->fini_arraysz / sizeof(uint64_t);
    for (uint64_t i = count; i > 0; i--) {
        uint64_t offset = 0;
        uint64_t address = 0;
        if (!u64_mul(i - 1, sizeof(uint64_t), &offset) ||
            !u64_add(module->fini_array, offset, &address)) {
            return WAND_ELF_ERR_INIT_FAILED;
        }
        const uint64_t* entry =
            (const uint64_t*)module_ptr(module, address, sizeof(uint64_t));
        if (!entry) return WAND_ELF_ERR_INIT_FAILED;
        uint64_t function = array_entry_address(module, *entry);
        if (function == 0) continue;
        void (*callback)(void) = (void (*)(void))(uintptr_t)function;
        callback();
    }
    return WAND_ELF_OK;
}

/* ------------------------------------------------------------------ */
/* Accessors and cleanup                                              */
/* ------------------------------------------------------------------ */

uintptr_t wand_elf_base(const WandElfModule* module) {
    return module ? module->bias : 0;
}

uint64_t wand_elf_entry(const WandElfModule* module) {
    if (!module || module->entry == 0) return 0;
    return (uint64_t)module->bias + module->entry;
}

const char* wand_elf_soname(const WandElfModule* module) {
    return module ? module->soname : NULL;
}

const char* wand_elf_interpreter(const WandElfModule* module) {
    return module ? module->interpreter : NULL;
}

size_t wand_elf_needed_count(const WandElfModule* module) {
    return module ? module->needed_count : 0;
}

const char* wand_elf_needed(const WandElfModule* module, size_t index) {
    if (!module || index >= module->needed_count) return NULL;
    return module->needed[index];
}

uint32_t wand_elf_flags_1(const WandElfModule* module) {
    return module ? module->flags_1 : 0;
}

const char* wand_elf_last_unresolved(const WandElfModule* module) {
    if (!module || module->unresolved[0] == '\0') return NULL;
    return module->unresolved;
}

void wand_elf_close(WandElfModule* module) {
    free_module(module);
}

const char* wand_elf_status_string(WandElfStatus status) {
    switch (status) {
        case WAND_ELF_OK: return "ok";
        case WAND_ELF_ERR_INVALID_ARGUMENT: return "invalid argument";
        case WAND_ELF_ERR_TRUNCATED: return "truncated ELF image";
        case WAND_ELF_ERR_BAD_MAGIC: return "bad ELF magic";
        case WAND_ELF_ERR_NOT_ELF64: return "not ELF64";
        case WAND_ELF_ERR_BAD_ENDIAN: return "not little-endian";
        case WAND_ELF_ERR_BAD_VERSION: return "bad ELF version";
        case WAND_ELF_ERR_BAD_TYPE: return "unsupported ELF type";
        case WAND_ELF_ERR_BAD_MACHINE: return "unsupported machine";
        case WAND_ELF_ERR_BAD_HEADER: return "bad ELF header";
        case WAND_ELF_ERR_BAD_PROGRAM_HEADER: return "bad program header";
        case WAND_ELF_ERR_SEGMENT_BOUNDS: return "segment out of bounds";
        case WAND_ELF_ERR_NO_LOAD_SEGMENT: return "no loadable segment";
        case WAND_ELF_ERR_BAD_DYNAMIC: return "bad dynamic section";
        case WAND_ELF_ERR_BAD_STRTAB: return "bad string table";
        case WAND_ELF_ERR_BAD_SYMTAB: return "bad symbol table";
        case WAND_ELF_ERR_BAD_HASH: return "bad symbol hash table";
        case WAND_ELF_ERR_BAD_RELA: return "bad RELA table";
        case WAND_ELF_ERR_BAD_RELOCATION: return "bad relocation";
        case WAND_ELF_ERR_UNSUPPORTED_RELOCATION:
            return "unsupported relocation type";
        case WAND_ELF_ERR_UNRESOLVED_SYMBOL: return "unresolved symbol";
        case WAND_ELF_ERR_SYMBOL_NOT_FOUND: return "symbol not found";
        case WAND_ELF_ERR_NOT_DYN: return "not an ET_DYN image";
        case WAND_ELF_ERR_BAD_BASE: return "bad load base";
        case WAND_ELF_ERR_OUT_OF_MEMORY: return "out of memory";
        case WAND_ELF_ERR_MMAP: return "mmap failed";
        case WAND_ELF_ERR_MPROTECT: return "mprotect failed";
        case WAND_ELF_ERR_INIT_FAILED: return "initialiser failed";
        default: return "unknown status";
    }
}
