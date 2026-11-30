# Dynamic linking and loadable modules

Status: design proposal plus hosted prototype. Baseline: `decff54` (dynamic
branch `b9fa5fa`).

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
2. **Hosted `jmpto` linkage (opt-in)** — `-p46` / `--p46-host` (or
   `--format=hosted-p46`) emits an `ET_REL` object whose Wand entry is
   `wand_generated_main` and whose `main` is a C ABI shim. Link that object
   with `src/loader/p46_loader.c` (or `libwand_p46.a`); see
   `loader/examples/hosted_jmpto_run.sh`. Static `-fp`/`-fr`/`-fk` output now
   fails clearly when a dynamic `jmpto` cannot be resolved, instead of leaving
   a zero-displacement call. Default object and module outputs are unchanged.
3. **Module discovery/registry (prototype)** — `__wand_jmpto_loader()` now
   checks explicit registrations first, then resolves a literal module name as
   a path relative to the current directory. Explicit
   `wand_p46_register_path()` still overrides. This is hosted-only convenience;
   the kernel path must register modules explicitly.
4. **PIC-clean objects (verified)** — `LOAD_BASE` is only used for flat
   program/raw/kernel images; `.wexp` keeps local addresses module-relative and
   emits relocations for imported symbols. `probes/wexp/base_probe.c` loads the
   same `fn_address.wexp` twice at different bases and checks each module's
   function address against its own `get_symbol()` result.
5. **Shared libw services (first slice)** — `wand_p46_register()` modules now
   also serve as versioned export providers. A caller's import resolves to a
   registered module export without a host resolver; re-registering the name
   replaces the provider without rebuilding the caller, and
   `wand_p46_unregister()` removes it. A caller can install a
   `WandP46CapabilityFn` to allow or deny bindings to registered providers;
   denials produce `WAND_P46_ERR_CAPABILITY`. A named import (for example
   `#import "mathlib"`) binds only to a provider registered under that name;
   the default `libc.ko` import still accepts any provider. An older export
   version produces `WAND_P46_ERR_VERSION_MISMATCH`. If no provider with that
   name is registered, the hosted loader tries `<name>.wexp` from
   `WAND_P46_PATH` (default: current directory) and registers it; explicit
   registration still wins. See `probes/wexp/service_probe.c` and
   `probes/wexp/named_service_probe.c`. Kernel mechanisms remain static.
6. **Optional ELF shared libraries** — new output formats, `ET_DYN`,
   `PT_DYNAMIC`, `.dynsym`, `.got`, `.plt`, `.rela.dyn`, real linker integration,
   and explicit interposition rules. Hosted only.

## Hosted prototype details

The generated `-fo` object leaves `rsp` at `8 mod 16` at C call sites because
Wand prologues force an odd multiple of 8 bytes of local space. Hosted C
callees compiled with SSE stack assumptions can fault on that misalignment. The
dynamic branch realigns only the two `__wand_jmpto_loader` call sequences by
allocating an odd number of 8-byte slots:

- expression form `jmpto(...)`: `sub rsp,0x18` / `add rsp,0x18`;
- statement form: slot count is forced odd instead of even.

No other call site or function prologue changes, so static output and benchmark
checksums stay untouched. The `-p46` example builds a `.wexp` worker and a
hosted object with its own C entry shim, then links only with `p46_loader.c`; it
expects exit status 66 from `(argc + 21) * 3` with `argc == 1`.

## Safety rules

- No Wand syntax changes.
- Static behavior stays byte-identical unless a new flag opts in.
- `.wexp` remains data; only a loader maps it and decides where it runs.
- Verify checksum equality before interpreting timings; C uses
  `-ffp-contract=off`; never `-march=native`.
- Never use `-fb`; the real format flags are `-fp`, `-fo`, `-fr`, `-fk`, `-fw`.
- Do not touch TUI library files; a separate agent owns them.
