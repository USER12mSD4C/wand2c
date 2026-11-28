# Dynamic linking and loadable modules

Status: design proposal. Baseline: `ede75d3`.

## Current linker model

`wand2c` has no ELF dynamic linking. The CLI accepts only `-fp`, `-fo`, `-fr`,
`-fk`, and `-fw` (`src/main.rs:105-119`, usage at `952-969`). `OutputFormat` has
no shared-library or PIC variant (`src/codegen.rs:22-30`). The compiler writes
output bytes directly; it does not invoke a system linker (`src/main.rs:623-687`).

`-fp` emits a fixed-address `ET_EXEC`: entry `0x400078`, one RWE `PT_LOAD`, no
`PT_INTERP` or `PT_DYNAMIC` (`src/abi.rs:529-658`). `-fo` emits a conventional
`ET_REL` object with `.rela.text` and `.symtab`; it is not a shared object
(`src/backend/x86/codegen.c:8476-8479`, `8971-9029`, `9158-9206`).

The existing dynamic-module mechanism is the P46 `.wexp` continuation object:

- flat Standard 4/6 Raw Binary, not ELF and not executable (`src/abi.rs:840-844`,
  `1064-1088`; `src/main.rs:670-687`);
- vendor section `100` is `WEXP_IMAGE`, section `101` is `WEXP_RELOCS`
  (`src/abi.rs:12-20`);
- exports are module-relative offsets (`src/abi.rs:963-972`);
- imports are unresolved call targets (`src/abi.rs:982-996`);
- relocation `1` is `64`/`S + A`, relocation `4` is `PC32`/`S + A - P`, with
  call-site addend `-4` (`src/abi.rs:998-1040`);
- the reference loader validates, maps, resolves, relocates, and calls `main`
  (`src/loader/p46_loader.c:292-343`, `376-447`, `468-509`).

Hosted `jmpto` calls go through `__wand_jmpto_loader`
(`src/backend/x86/codegen.c:6355-6432`, `6862-6873`), supplied by the reference
loader library (`loader/Makefile:1-19`).

## Decision

Keep `-fp` static for kernels, boot code, freestanding targets, and
checksum-sensitive benchmarks. Use P46/WEXP modules for dynamic code. Do not
add ELF shared-library semantics to the kernel path.

ELF `.so` support is a later, hosted-only compatibility feature.

## Planned phases

1. **Contract documentation** — this document plus the OS-facing report.
2. **Hosted `jmpto` linkage** — add an opt-in compiler mode that links generated
   code with `libwand_p46.a`/`.so`; fail clearly when `jmpto` is used without
   it. Unresolved calls must not remain zero-displacement calls
   (`src/backend/x86/codegen.c:8353-8363`).
3. **Module discovery/registry** — remove mandatory manual
   `wand_p46_register_path()` plumbing (`src/loader/p46_loader.c:580-615`) for
   simple hosted cases; keep explicit registration as an override.
4. **PIC-clean objects** — remove absolute `LOAD_BASE`/`0x400078` assumptions
   from module code (`src/backend/x86/codegen.c:30`, `3216-3233`, `8373-8402`)
   and prove the same `.wexp` loads at two different bases.
5. **Shared libw services** — move policy/helper libraries into versioned P46
   modules while kernel mechanisms stay static.
6. **Optional ELF shared libraries** — new output formats, `ET_DYN`,
   `PT_DYNAMIC`, `.dynsym`, `.got`, `.plt`, `.rela.dyn`, real linker integration,
   and explicit interposition rules. Hosted only.

## Safety rules

- No Wand syntax changes.
- Static behavior stays byte-identical unless a new flag opts in.
- `.wexp` remains data; only a loader maps it and decides where it runs.
- Verify checksum equality before interpreting timings; C uses
  `-ffp-contract=off`; never `-march=native`.
- Never use `-fb`; the real format flags are `-fp`, `-fo`, `-fr`, `-fk`, `-fw`.
- Do not touch TUI library files; a separate agent owns them.
