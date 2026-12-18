# KPM build model (ADR)

Status: The build graph, `kpm plan`, the native incremental executor, and the
`kpm init` hello migration are implemented. The executor is sequential. package
link requirements and package-owned compile sources remain future work.

## Context

The old target-level `[build]` section was a hello-world prototype. It has now
been removed from the code, target schema and documentation. Real kernel
workspaces need:

- different cflags per source group;
- independent link steps and outputs (kernel, user ELF, link checks, smoke
  payloads);
- package-provided compile requirements that apply only to consumers of the
  package;
- ordered link inputs, static archives and whole-archive groups;
- multiple outputs per platform target.

The target `[build]` prototype has been removed. The `[commands].build` external
command remains as an explicit custom-build hook for targets that do not have a
build graph. The new graph is self-contained and does not inherit target
`[compile]` flags. The package `[build]` table below is a different mechanism
(package build requirements), not the removed target builder.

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
- A target may have both `[commands]` data and the new graph; when the graph is
  present, `kpm plan` and `kpm build` use it. `[commands].build` is the external
  fallback for targets without a graph. A target `[build]` section is rejected.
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

## Plan implementation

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
`build/high-smoke.bin` link target. `kpm build` now executes the build graph for
both targets; direct `make` remains available through the old `[commands]`
Makefile path. Generated plan commands were also executed and booted under QEMU,
and `kpm test-matrix` passes.

## Executor

KPM now has a native, sequential, incremental executor:

- compile, archive, link and objcopy actions are derived from the same graph as
  `kpm plan` and run directly via `argv` (no shell);
- it creates object/output directories and removes a stale output before
  rebuilding it;
- each successful action writes a command+input signature sidecar
  (`<output>.kpm-cmd`); a step is skipped only when the output exists, the
  signature matches, direct inputs are not newer, and dependency checks pass;
- compile steps use GCC depfiles when `-MMD`/`-MD` is present; `-MF` is honored.
  Dependency files are read on the next run, so header changes rebuild affected
  objects only;
- link steps treat the linker script, the generated link prelude, and package
  `.ld` artifacts as inputs;
- compile-group `needs`, archive inputs and link inputs determine execution
  order; target-scoped object paths isolate platform targets.

The executor is not parallel yet. It does not vendor Ninja and does not invoke
an external `ninja` command. Vendoring Ninja is technically possible (Apache-2.0,
C++), but it would add a C++ build-time dependency and a maintained upstream
fork to a C11 tool. The native executor was chosen first because it keeps KPM
self-contained and because the current graph is small. A vendored Ninja remains
a possible later backend behind the executor interface if parallel execution or
more advanced rebuild semantics justify it.

## Migration status

1. Land the plan model and `kpm plan`. Done.
2. Make the plan reproduce `kt-demo`'s Makefile, including archives,
   `--whole-archive` and multiple link outputs. Done.
3. Choose and implement the executor. Done: native sequential incremental
   executor.
4. Migrate `kpm init`'s hello template from the frozen `[build]` prototype.
   Done: it now generates a compile profile, compile group, link target and
   direct QEMU run argv.

The old target `[build]` prototype has been removed completely; it is no longer
accepted by the target schema.
