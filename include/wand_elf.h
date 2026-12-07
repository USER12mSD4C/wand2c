#ifndef WAND_ELF_H
#define WAND_ELF_H

/* Minimal ELF64 dynamic loader interface for hosted Linux/x86-64.
 *
 * This is deliberately independent of the Standard 4/6 (P46) continuation
 * loader in wand_p46.h. It loads ordinary System V ELF shared objects from a
 * memory image, applies the relocation types needed for a first working
 * slice, and can run initialisers.
 *
 * The loader only supports ELF64, little-endian, EM_X86_64 images. Inspection
 * accepts both ET_DYN and ET_EXEC; mapping only accepts ET_DYN.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WAND_ELF_OK = 0,
    WAND_ELF_ERR_INVALID_ARGUMENT,
    WAND_ELF_ERR_TRUNCATED,
    WAND_ELF_ERR_BAD_MAGIC,
    WAND_ELF_ERR_NOT_ELF64,
    WAND_ELF_ERR_BAD_ENDIAN,
    WAND_ELF_ERR_BAD_VERSION,
    WAND_ELF_ERR_BAD_TYPE,
    WAND_ELF_ERR_BAD_MACHINE,
    WAND_ELF_ERR_BAD_HEADER,
    WAND_ELF_ERR_BAD_PROGRAM_HEADER,
    WAND_ELF_ERR_SEGMENT_BOUNDS,
    WAND_ELF_ERR_NO_LOAD_SEGMENT,
    WAND_ELF_ERR_BAD_DYNAMIC,
    WAND_ELF_ERR_BAD_STRTAB,
    WAND_ELF_ERR_BAD_SYMTAB,
    WAND_ELF_ERR_BAD_HASH,
    WAND_ELF_ERR_BAD_RELA,
    WAND_ELF_ERR_BAD_RELOCATION,
    WAND_ELF_ERR_UNSUPPORTED_RELOCATION,
    WAND_ELF_ERR_UNRESOLVED_SYMBOL,
    WAND_ELF_ERR_SYMBOL_NOT_FOUND,
    WAND_ELF_ERR_NOT_DYN,
    WAND_ELF_ERR_BAD_BASE,
    WAND_ELF_ERR_OUT_OF_MEMORY,
    WAND_ELF_ERR_MMAP,
    WAND_ELF_ERR_MPROTECT,
    WAND_ELF_ERR_INIT_FAILED
} WandElfStatus;

/* Resolve an undefined symbol name to a host address. Return NULL when the
 * symbol cannot be satisfied. Weak undefined symbols are bound to zero when
 * the resolver returns NULL; strong ones fail the load. */
typedef void* (*WandElfResolveFn)(const char* name, void* ctx);

typedef struct {
    WandElfResolveFn resolve;
    void* ctx;
    /* Run DT_INIT_ARRAY after relocations and final page protections. This is
     * off by default because initialisers in an arbitrary shared object may
     * assume a fully initialised C runtime or other libraries. */
    int run_init_array;
} WandElfOptions;

typedef struct WandElfModule WandElfModule;

/* Read-only description produced by wand_elf_inspect(). String pointers point
 * into the caller's image buffer and are only valid while that buffer lives. */
typedef struct {
    uint16_t type;
    uint16_t machine;
    uint64_t entry;
    uint64_t min_vaddr;
    uint64_t max_vaddr;
    size_t image_size;
    size_t load_segment_count;
    int has_dynamic;
    int has_interp;
    const char* interpreter;
    const char* soname;
    size_t needed_count;
    uint32_t flags_1;
} WandElfInfo;

/* Parse and validate an ELF image without mapping it. Accepts ET_DYN and
 * ET_EXEC. `image` is borrowed for the duration of the call (and string
 * pointers in `out_info` remain tied to it). */
WandElfStatus wand_elf_inspect(const void* image, size_t size,
                               WandElfInfo* out_info);

/* Load an ET_DYN image.
 *
 * `base` is the load bias added to the image's virtual addresses. Pass 0 to
 * let the loader reserve an address automatically (reported later by
 * wand_elf_base()). A non-zero base must be page-aligned and is mapped with
 * MAP_FIXED_NOREPLACE where the platform supports it.
 *
 * `options` may be NULL. The image is copied into the mapping; the caller may
 * free `image` as soon as this function returns. On failure `*out_module` is
 * set to NULL. */
WandElfStatus wand_elf_open(const void* image, size_t size,
                           const WandElfOptions* options, uintptr_t base,
                           WandElfModule** out_module);

/* Look up an exported symbol by name. Uses DT_HASH, then DT_GNU_HASH, then a
 * bounded linear scan of the dynamic symbol table. */
WandElfStatus wand_elf_get_symbol(WandElfModule* module, const char* name,
                                 void** out_address);

/* Run DT_INIT_ARRAY entries in order. Entries are expected to contain final
 * addresses after relocation; an entry that still holds an image-relative
 * virtual address is adjusted by the load bias for compatibility. */
WandElfStatus wand_elf_run_init(WandElfModule* module);

/* Run DT_FINI_ARRAY entries in reverse order. */
WandElfStatus wand_elf_run_fini(WandElfModule* module);

uintptr_t wand_elf_base(const WandElfModule* module);
/* Relocated entry address, or 0 when the image has no entry point. */
uint64_t wand_elf_entry(const WandElfModule* module);
const char* wand_elf_soname(const WandElfModule* module);
const char* wand_elf_interpreter(const WandElfModule* module);
size_t wand_elf_needed_count(const WandElfModule* module);
const char* wand_elf_needed(const WandElfModule* module, size_t index);
uint32_t wand_elf_flags_1(const WandElfModule* module);

/* Name of the last symbol the resolver could not satisfy, or NULL. */
const char* wand_elf_last_unresolved(const WandElfModule* module);

/* Unmap the image and release all loader-owned memory. This does not run
 * DT_FINI_ARRAY; call wand_elf_run_fini() first when that is wanted. */
void wand_elf_close(WandElfModule* module);

const char* wand_elf_status_string(WandElfStatus status);

#ifdef __cplusplus
}
#endif

#endif
