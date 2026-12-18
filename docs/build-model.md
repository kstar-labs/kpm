# KPM build model (ADR)

Status: Phase 1 accepted — `kpm plan` only; execution deferred.

## Context

The old target-level `[build]` section was a hello-world prototype. It has one
source list, one set of cflags/ldflags, one linker command, and one output. Real
kernel workspaces need at least:

- different cflags per source group;
- independent link steps and outputs (kernel, user ELF, link checks, smoke
  payloads);
- package-provided compile requirements that apply only to consumers of that
  package;
- multiple outputs from one platform target.

The `[build]` prototype is frozen and is not the basis for the new build model.
The old `[commands]` path stays compatible. This ADR replaces the prototype with
an explicit build graph and a plan phase; it does not yet add an executor.

## Terms

- **target**: platform, architecture, boot protocol and toolchain selection.
  Example: `x86_64/qemu-q35/multiboot1`.
- **compile group**: an ordered set of sources compiled with the same flag set.
  This is the unit for per-file flag differences. A file that needs different
  flags belongs in a different group (or a single-file group).
- **link target**: one final link step with ordered inputs, ldflags, optional
  linker script, output format and output path. A target can have multiple link
  targets.
- **package build requirement**: data a package exposes to consumers. In phase 1
  this is public cflags from one package `[build]` table; package include dirs
  remain the existing `include` list.
- **target baseline**: target-level `[compile].cflags` / `ldflags`. These are
  platform/ABI defaults, not the complete build configuration.

## Target schema

Target files keep `[target]` and `[compile]`, and gain:

```toml
[toolchain]
cc = "cc"
objcopy = "objcopy"

[[compile_group]]
name = "kb"
sources = ["ports/kb/kb_impl.c"]
deps = ["kb", "ktypes"]
cflags = ["-mcmodel=small"]
include = ["kernel/include"]

[[link_target]]
name = "kernel"
inputs = ["kb", "kt", "km", "ks", "kernel"]
ldflags = ["-Wl,-z,noexecstack"]
linker_script = "kernel/arch/x86_64/link.ld"
output = "build/kernel.bin"
format = "binary"
```

Field rules:

- `[toolchain].cc` defaults to `cc`; `[toolchain].objcopy` defaults to
  `objcopy`.
- `[[compile_group]].name` is unique inside one target.
- `sources` are files or directories; directories are scanned recursively for
  `.c`, `.S` and `.s`. `.` and `..` components and absolute paths are rejected.
- `deps` is a list of workspace package names. Only the dependency closure of
  these packages contributes package cflags and include dirs.
- `include` contains extra project include roots. Project include flags are
  emitted before package include flags, so a project can provide a shim that
  takes precedence over a package header.
- `[[link_target]].inputs` are compile group names in link order. Phase 1 only
  supports object groups, not archives or whole-archive wrappers.
- `format` is `binary` (default) or `elf`. For `binary`, KPM links an `.elf` and
  adds an `objcopy -O binary` command; for `elf`, the link output is the final
  output.
- A target may have both old `[commands]`/`[build]` data and the new graph;
  `kpm plan` uses only the new graph. `kpm build` still uses the old path until
  an executor is added.
- Target config hashing includes the compile groups and link targets. Changing
  the graph requires `kpm sync --update`, just like changing target cflags.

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
existing `include` list and are handled the same way. Package link requirements
(linker fragments, link inputs and link-order requirements) are not implemented
in phase 1; kb's linker fragment is still made discoverable by the existing link
prelude and the user link script.

Later, package-owned compilation must still use this one `[build]` recipe. A
package will not be allowed to select different modes per target; if a different
build is truly required, it must be a different package or version.

## Flag precedence (phase 1)

Compile command arguments are emitted in this order:

1. target `[compile].cflags`;
2. package `build.cflags`, in dependency-closure order (direct `deps` order,
   then each package's dependencies recursively, pre-order, de-duplicated);
3. compile-group `cflags`;
4. project include flags from compile-group `include`;
5. package include flags from the dependency closure.

Later entries are intended to override earlier related flags (for example a
group can append `-mcmodel=kernel` after a baseline `-mcmodel=small`).
`-Werror`/`-w` and similar last-wins options follow this order.

Link command arguments are emitted in this order:

1. KPM's generated linker prelude, when there are `.ld` artifacts;
2. target `[compile].ldflags`;
3. link-target `ldflags`;
4. `-Wl,-T,<linker_script>`, when declared;
5. `-o <elf>` and then input objects in link order.

There is no per-source `ldflags`. Link flags belong to a link target; if a
subset of objects needs a different link behavior, it needs a different link
target or explicit future link-item support.

## Lockfile

`kpm.lock` records package resolution and package build requirements:

- package `build_cflags` (in addition to the existing package metadata,
  generator, include list, artifacts, dependencies and manifest hash);
- the target build-graph hash: target identity, `[compile]` baseline, compile
  groups and link targets, via the target config hash;
- it does not record generated compile/link command lines.

`kpm plan` requires a synced lock and validates the target hash. Executed
commands are a deterministic function of target files plus the locked package
set and package build requirements. Toolchain executable paths are environment
configuration and are not part of the lock. As a result, changing a compile
group or link target requires `kpm sync --update`; changing a package's
`[build].cflags` requires `kpm sync --update` as well.

## Phase 1 implementation

- `kpm plan [--target NAME]` prints comments and shell-quoted commands to stdout.
- It prints every source compile command for every compile group and every link
  command (plus the `objcopy` command for binary outputs) for every link target.
- It does not create build outputs and does not invoke a compiler or linker.
- It writes only the generated linker prelude under `.kpm`, which is build
  infrastructure rather than an executed build.
- There is no per-file flag override in phase 1; use small groups.
- There is no static archive, `--whole-archive`, linker-fragment contribution or
  package-owned compile source handling yet.

## Executor and Ninja

Executor work is deliberately separate from this model. KPM does not invoke an
external `ninja` command. Vendoring Ninja is technically possible:
Ninja is Apache-2.0 licensed, but it is C++ and would add a C++ build-time
dependency and a maintained upstream fork to a C11 tool. If that direction is
chosen later, it should be behind an internal executor interface, pinned to a
specific upstream revision with its license and notices, and built into the KPM
distribution rather than installed as a separate user tool.

The alternative is a small KPM-native executor for this graph. The decision is
deferred until the build model and a plan equivalent to `kt-demo`'s Makefile are
both verified. The plan format must not assume Ninja.

## Migration order

1. Land this plan model and `kpm plan`.
2. Make `kpm plan` reproduce `kt-demo`'s Makefile, including archive/whole-archive
   and multiple link outputs if required by the final model.
3. Choose and add the executor.
4. Migrate `kpm init`'s hello template from the frozen `[build]` prototype to the
   new model.

The old `[build]` prototype remains available for the current hello demo but is
not a stable extension point.
