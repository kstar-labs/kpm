# KPM build model (ADR)

Status: Phase 1 plan model is implemented and `kt-demo` now has a `kpm plan`
graph. The executor is the next phase. The old target `[build]` prototype remains
frozen for the hello template.

## Context

The old target-level `[build]` section was a hello-world prototype. It had one
source list, one set of cflags/ldflags, one linker command and one output. Real
kernel workspaces need:

- different cflags per source group;
- independent link steps and outputs (kernel, user ELF, link checks, smoke
  payloads);
- package-provided compile requirements that apply only to consumers of the
  package;
- ordered link inputs, static archives and whole-archive groups;
- multiple outputs per platform target.

`[build]` is frozen and is not the basis for the new model. The old
`[commands]`/`[build]` path remains compatible until the executor and migration
are complete. The new graph is self-contained and does not inherit target
`[compile]` flags.

## Terms

- **target**: platform, architecture, boot protocol and toolchain selection.
  Example: `x86_64/qemu-q35/multiboot1`.
- **compile profile**: a named reusable set of cflags and project include roots.
  It contains no package dependencies.
- **compile group**: an ordered set of sources with a profile (optional), package
  dependencies, package-independent cflags/include roots and optional link-target
  dependencies. This is the unit for per-file flag differences.
- **archive**: an ordered set of compile groups combined with `ar rcs`.
- **link target**: one final link command with ordered link inputs, ldflags,
  optional linker script, output format and output path. A target can have
  multiple link targets.
- **package build requirement**: data a package exposes to consumers. In phase 1
  this is public cflags from one package `[build]` table. Package include dirs
  remain the existing `include` list.

## Target schema

```toml
[target]
name = "x86_64-qemu-q35-multiboot1"
arch = "x86_64"
platform = "qemu-q35"
boot = "multiboot1"

[config]
SMP = "4"

[toolchain]
cc = "gcc"
ar = "ar"
objcopy = "objcopy"

[[compile_profile]]
name = "kernel"
cflags = ["-mcmodel=small", "-DCPU=$(SMP)"]
include = ["kernel/include"]

[[compile_group]]
name = "kb"
sources = ["ports/kb/kb_impl.c"]
deps = ["kb"]
profile = "kernel"

[[compile_group]]
name = "user_elf"
sources = ["kernel/arch/x86_64/user_elf.S"]
profile = "kernel"
needs = ["user"]

[[archive]]
name = "kt_lib"
inputs = ["kt"]
output = "build/libkt.a"

[[link_target]]
name = "kernel"
inputs = ["-Wl,--start-group", "kernel", "kt_lib", "-Wl,--end-group"]
ldflags = ["-nostdlib", "-Wl,--defsym=KB_LOAD_BASE=$(KB_LOAD_BASE)"]
linker_script = "kernel/arch/x86_64/link.ld"
output = "build/kernel.bin"
format = "binary"
```

Rules:

- `[toolchain].cc` defaults to `cc`, `ar` to `ar`, `objcopy` to `objcopy`.
  Toolchain executable paths are environment configuration and are not in the
  lock.
- `[[compile_profile]].include` and cflags are reusable project settings.
- `[[compile_group]].sources` are files or directories; directories are scanned
  recursively for `.c`, `.S` and `.s`, atomically sorted. Absolute paths and
  `.`/`..` components are rejected.
- `deps` is a list of workspace package names. Only the dependency closure of
  these packages contributes package cflags and include dirs.
- `needs` is a list of link target names. It creates build ordering edges; it is
  used for embedded generated files such as `user_elf.S` needing the user ELF.
- `[[archive]].inputs` are compile group names. The archive is built with
  `ar rcs` before any link target that uses it.
- `[[link_target]].inputs` is an ordered link-item list. Entries beginning with
  `-` are raw linker arguments (for example `-Wl,--whole-archive`). All other
  entries name a compile group or an archive. Compile group and archive names
  must not collide.
- `format` is `binary` (default) or `elf`. For `binary`, KPM links an `.elf` and
  prints an `objcopy -O binary` command; for `elf`, the link output is the final
  output.
- Object paths are target-scoped: `build/obj/<target>/<group>/<source>.o`.
  Targets therefore do not overwrite each other's objects.
- A target may have both old `[commands]`/`[build]` data and the new graph;
  `kpm plan` uses only the new graph. `kpm build` still uses the old path until
  the executor is implemented.
- Target config hashing includes compile profiles, compile groups, archives and
  link targets. The legacy `[compile]` flags are still hashed for old build
  compatibility, but the new plan does not use them.

## Package build requirements

A package has at most one build method. `[build]` is a table, not an array of
tables; `[[build]]`, build variants and per-target package build modes are
rejected. In phase 1:

```toml
[build]
cflags = ["-mno-red-zone", "-DKB_CONFIG_DEBUG=1"]
```

`build.cflags` are public compile requirements. They are added to any compile
group whose `deps` closure contains the package. Package includes come from the
existing `include` list and also come only through the dependency closure.

Package link requirements (linker fragments, link inputs, link order) are not
implemented in phase 1. `kb`'s linker fragment is still made discoverable by the
existing link prelude and the user linker script.

Later package-owned compilation must use this one `[build]` recipe. A package
will not be allowed to select different modes per target; a different build
method requires a different package or version.

## Flags and variable expansion

Compile arguments are emitted in this order:

1. compile-profile cflags;
2. package `build.cflags`, in dependency-closure order (direct `deps` order,
   then each package's dependencies recursively, pre-order, de-duplicated);
3. compile-group cflags;
4. project include flags from compile-group `include`;
5. project include flags from compile-profile `include`;
6. package include flags from the dependency closure.

Later entries are intended to override earlier related flags. There are no
per-source overrides; use a small compile group.

Link arguments are emitted in this order:

1. KPM's generated linker prelude, when there are `.ld` artifacts;
2. link-target `ldflags`;
3. `-Wl,-T,<linker_script>`, when declared;
4. `-o <elf>` and the ordered link items (`inputs`).

There is no per-source `ldflags`; link flags belong to a link target.

Build flags may reference target `[config]` values using `$(NAME)` or `${NAME}`.
This is resolved when generating the plan, without a shell. Undefined variables
are errors. For example `-DCPU=$(SMP)` uses the target's `SMP` value. `$$` emits a
literal `$`.

## Lockfile

`kpm.lock` records package resolution and package build requirements:

- package `build_cflags` (in addition to existing package metadata, generator,
  include list, artifacts, dependencies and manifest hash);
- the target build-graph hash: target identity, legacy `[compile]`, compile
  profiles, compile groups, archives and link targets, via the target config
  hash;
- it does not record generated compile/link command lines.

`kpm plan` requires a synced lock and validates the target hash. The plan is a
deterministic function of target files plus the locked package set and package
build requirements. Changing a compile profile, group, archive or link target
requires `kpm sync --update`; changing package `[build].cflags` also requires
`kpm sync --update`. Toolchain executable paths are environment configuration
and are not part of the lock.

## Phase 1 implementation

- `kpm plan [--target NAME]` prints comments and shell-quoted commands to stdout.
- It prints compile commands, archive commands, link commands and binary-level
  `objcopy` commands.
- Commands are emitted in dependency order: compile groups with `needs` wait for
  their link targets; archives wait for their compile groups; link targets wait
  for their compile group/archive inputs. Dependency cycles are errors.
- It does not create build outputs or run a compiler, linker or archive tool.
- It writes only `.kpm/kpm-link-prelude.ld`, which is build infrastructure rather
  than an executed build.
- There is no per-file flag override, no package link requirement, and no
  package-owned compile source yet.

## kt-demo migration

`kt-demo` now carries the new graph in both target files while retaining its old
`[commands]` Makefile path. Its main target models:

- compile groups for `kb`, `kt`, `km`, `ks`, the kernel/ports/arch sources,
  vendored `lwext4`, the embedded user ELF assembly, the user image, and the link
  check stub/entry;
- archive outputs `build/libkt.a`, `build/libkm.a`, `build/libks.a`;
- link targets for `build/user-demo.elf`, `build/kt-demo.bin` and
  `build/check-link`;
- the `user_elf` compile group depending on the `user` link target.

Its high target models the high-VMA `kb` + `high_smoke` compile groups and
`build/high-smoke.bin` link target. `kpm plan` output for both targets was
executed manually and the resulting binaries were validated by the existing
`kpm test-matrix`; the old Makefile path still builds and runs.

## Executor and Ninja

Executor work is deliberately separate from this model. KPM does not invoke an
external `ninja` command. Vendoring Ninja is technically possible: Ninja is
Apache-2.0 licensed, but it is C++ and would add a C++ build-time dependency and a
maintained upstream fork to a C11 tool. If that direction is chosen later, it
should sit behind an internal executor interface, be pinned to a specific
upstream revision with its license and notices, and be built into the KPM
distribution rather than installed as a separate user tool.

The alternative is a small KPM-native executor for this graph. The decision is
deferred until the plan model is stable. The plan format does not assume Ninja.

## Migration order

1. Land the plan model and `kpm plan`. Done.
2. Make the plan reproduce `kt-demo`'s Makefile, including archives,
   `--whole-archive` and multiple link outputs. Done: the graph and plan are
   implemented and the generated commands were executed and booted under QEMU.
   `kpm build` still drives the old Makefile until the executor phase.
3. Choose and implement the executor.
4. Migrate `kpm init`'s hello template from the frozen `[build]` prototype.

The old `[build]` prototype remains available for the current hello demo but is
not a stable extension point.
