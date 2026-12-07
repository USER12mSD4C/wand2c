/* Hosted test for the minimal ELF loader.
 *
 * Usage: elf_loader_test <shared-object>
 *
 * The shared object may be as small as the example in the task description.
 * If it exports get_external/call_external, the resolver path is exercised
 * too. Build normally with:
 *
 *   gcc -std=c11 -Wall -Wextra -Werror -Iinclude \
 *       src/loader/elf_loader.c loader/examples/elf_loader_test.c \
 *       -o /tmp/elf_loader_test
 */
#include "wand_elf.h"

#include <elf.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int failures;

static void check(int condition, const char* what) {
    if (condition) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static unsigned char* read_file(const char* path, size_t* out_size) {
    FILE* file = fopen(path, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    long end = ftell(file);
    if (end < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    size_t size = (size_t)end;
    unsigned char* data = (unsigned char*)malloc(size ? size : 1);
    if (!data) {
        fclose(file);
        return NULL;
    }
    if (size && fread(data, 1, size, file) != size) {
        free(data);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *out_size = size;
    return data;
}

/* Symbols supplied by the test executable to the loaded module. */
static int external_value = 41;

static int external_add(int value) {
    return value + 1;
}

static void* test_resolver(const char* name, void* context) {
    (void)context;
    if (strcmp(name, "external_value") == 0) return &external_value;
    if (strcmp(name, "external_add") == 0) {
        union {
            int (*function)(int);
            void* object;
        } cast;
        cast.function = external_add;
        return cast.object;
    }
    return NULL;
}

static int (*int_fn(void* address))(void) {
    union {
        void* object;
        int (*function)(void);
    } cast;
    cast.object = address;
    return cast.function;
}

static int (*int_int_fn(void* address))(int) {
    union {
        void* object;
        int (*function)(int);
    } cast;
    cast.object = address;
    return cast.function;
}

static void* lookup(WandElfModule* module, const char* name) {
    void* address = NULL;
    WandElfStatus status = wand_elf_get_symbol(module, name, &address);
    if (status != WAND_ELF_OK) {
        printf("lookup %s: %s\n", name, wand_elf_status_string(status));
        return NULL;
    }
    return address;
}

static void exercise(WandElfModule* module, int rich) {
    void* address = lookup(module, "get_counter");
    if (address) {
        int value = int_fn(address)();
        printf("get_counter() = %d\n", value);
        check(value == 8, "get_counter() == 8");
    } else {
        check(0, "get_counter exported");
    }

    address = lookup(module, "counter_addr");
    if (address) {
        union {
            void* object;
            int* (*function)(void);
        } cast;
        cast.object = address;
        int* counter = cast.function();
        check(counter != NULL && *counter == 7, "counter_addr() points at 7");
    } else {
        check(0, "counter_addr exported");
    }

    address = lookup(module, "get_external");
    if (address) {
        int value = int_fn(address)();
        printf("get_external() = %d\n", value);
        check(value == 41, "get_external() resolved GLOB_DAT");
    } else if (rich) {
        check(0, "get_external exported");
    }

    address = lookup(module, "call_external");
    if (address) {
        int value = int_int_fn(address)(41);
        printf("call_external(41) = %d\n", value);
        check(value == 42, "call_external() resolved JUMP_SLOT");
    } else if (rich) {
        check(0, "call_external exported");
    }

    address = lookup(module, "init_was_run");
    if (address) {
        int value = int_fn(address)();
        printf("init_was_run() = %d\n", value);
        check(value == 1, "DT_INIT_ARRAY ran during open");
    }

    address = lookup(module, "fini_was_run");
    if (address) {
        check(int_fn(address)() == 0, "DT_FINI_ARRAY not yet run");
        check(wand_elf_run_fini(module) == WAND_ELF_OK, "run_fini returns ok");
        check(int_fn(address)() == 1, "DT_FINI_ARRAY ran on request");
    }
}

static int load_and_exercise(const unsigned char* image, size_t size,
                             uintptr_t base, int rich) {
    WandElfOptions options;
    memset(&options, 0, sizeof(options));
    options.resolve = test_resolver;
    options.run_init_array = 1;

    WandElfModule* module = NULL;
    WandElfStatus status = wand_elf_open(image, size, &options, base, &module);
    if (status != WAND_ELF_OK) {
        printf("open at %s base: %s\n",
               base ? "fixed" : "automatic",
               wand_elf_status_string(status));
        return 0;
    }

    uintptr_t actual = wand_elf_base(module);
    printf("loaded at 0x%lx (requested %s)\n",
           (unsigned long)actual, base ? "fixed" : "automatic");
    check(actual != 0, "load base is non-zero");
    check((actual % (uintptr_t)sysconf(_SC_PAGESIZE)) == 0,
          "load base is page-aligned");
    if (base) check(actual == base, "fixed base honoured");

    exercise(module, rich);
    wand_elf_close(module);
    return 1;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s <shared-object>\n", argv[0]);
        return 2;
    }

    size_t size = 0;
    unsigned char* image = read_file(argv[1], &size);
    if (!image) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }

    WandElfInfo info;
    WandElfStatus status = wand_elf_inspect(image, size, &info);
    if (status != WAND_ELF_OK) {
        printf("inspect failed: %s\n", wand_elf_status_string(status));
        free(image);
        return 1;
    }
    printf("inspect: type=%u machine=%u loads=%zu span=%zu dynamic=%d "
           "needed=%zu soname=%s\n",
           info.type, info.machine, info.load_segment_count, info.image_size,
           info.has_dynamic, info.needed_count,
           info.soname ? info.soname : "(none)");
    check(info.type == ET_DYN, "image is ET_DYN");
    check(info.machine == EM_X86_64, "image is x86-64");
    check(info.load_segment_count >= 2, "has multiple PT_LOAD segments");
    check(info.has_dynamic, "has PT_DYNAMIC");
    check(info.image_size > 0, "has a non-empty load span");

    WandElfInfo truncated;
    size_t short_size = size > 16 ? 16 : size;
    status = wand_elf_inspect(image, short_size, &truncated);
    check(status == WAND_ELF_ERR_TRUNCATED, "short image rejected");

    int rich = strstr(argv[1], "elfmod") != NULL &&
               strstr(argv[1], "simple") == NULL &&
               strstr(argv[1], "init") == NULL;
    int loaded = load_and_exercise(image, size, 0, rich);

    if (loaded) {
        size_t span = info.image_size;
        void* probe = mmap(NULL, span, PROT_NONE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (probe != MAP_FAILED) {
            uintptr_t fixed = (uintptr_t)probe;
            munmap(probe, span);
            load_and_exercise(image, size, fixed, rich);
        }
    }

    free(image);
    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
