#!/bin/sh
# Integration tests for kpm. Uses only local git repositories and file:// registry files.
set -eu

KPM_INPUT="${1:-build/kpm}"
case "$KPM_INPUT" in
    /*) KPM="$KPM_INPUT" ;;
    *) KPM="$(pwd)/$KPM_INPUT" ;;
esac
TEST_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$TEST_DIR/.." && pwd)
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

say() { printf '\n== %s ==\n' "$*"; }
fail() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }

expect_fail() {
    label="$1"
    shift
    if "$@" >"$TMP/out" 2>&1; then
        cat "$TMP/out" >&2
        fail "$label unexpectedly succeeded"
    fi
}

git_commit() {
    repo="$1"
    git -C "$repo" add -A
    git -C "$repo" -c user.name=test -c user.email=test@example.invalid \
        commit -q -m "fixture"
}

make_repo() {
    repo="$1"
    mkdir -p "$repo"
    git -C "$repo" init -q
    printf 'build/\n' > "$repo/.gitignore"
}

make_liba() {
    repo="$1"
    make_repo "$repo"
    cat > "$repo/kpackage.toml" <<'EOF'
[package]
name = "liba"
version = "0.1.0"
license = "MIT"
contract = "liba-abi-1"
repository = "https://example.invalid/liba"
include = ["include"]

[generate]
argv = ["sh", "gen.sh"]
version = "0.1.0"

[support]
arch = ["any"]
platform = ["any"]

[[artifact]]
from = "build/a.h"
to = "include/a.h"
EOF
    cat > "$repo/gen.sh" <<'EOF'
#!/bin/sh
set -eu
mkdir -p build
cat > build/a.h <<'HDR'
#ifndef LIBA_H
#define LIBA_H
#define LIBA 1
#endif
HDR
EOF
    git_commit "$repo"
}

make_libb() {
    repo="$1"
    make_repo "$repo"
    cat > "$repo/kpackage.toml" <<'EOF'
[package]
name = "libb"
version = "0.2.0"
license = "MIT"
contract = "libb-abi-1"
repository = "https://example.invalid/libb"
include = ["include"]

[generate]
argv = ["sh", "gen.sh"]
version = "0.2.0"

[support]
arch = ["any"]
platform = ["any"]

[[artifact]]
from = "build/b.h"
to = "include/b.h"

[[artifact]]
from = "build/b.ld"
to = "linker/b.ld"

[[dependency]]
name = "liba"
version = "^0.1"
EOF
    cat > "$repo/gen.sh" <<'EOF'
#!/bin/sh
set -eu
mkdir -p build
cat > build/b.h <<'HDR'
#ifndef LIBB_H
#define LIBB_H
#include "a.h"
#define LIBB (LIBA + 1)
#endif
HDR
cat > build/b.ld <<'LD'
.testfrag : { KEEP(*(.testfrag)) }
LD
EOF
    git_commit "$repo"
}

write_targets() {
    ws="$1"
    mkdir -p "$ws/targets"
    cat > "$ws/targets/native.toml" <<'EOF'
[target]
name = "native"
arch = "x86_64"
platform = "test"
boot = "none"

[config]
MODE = "native"

[compile]
cflags = ["-Os"]
ldflags = []

[commands]
build = ["sh", "build.sh"]
run = ["sh", "run.sh"]
EOF
    cat > "$ws/targets/alt.toml" <<'EOF'
[target]
name = "alt"
arch = "x86_64"
platform = "test"
boot = "none"

[config]
MODE = "alt"

[compile]
cflags = ["-O2"]
ldflags = []

[commands]
build = ["sh", "build.sh"]
run = ["sh", "run.sh"]
EOF
    cat > "$ws/build.sh" <<'EOF'
#!/bin/sh
set -eu
[ -n "${MODE:-}" ]
[ -n "${KPM_TARGET:-}" ]
[ -n "${KPM_INCLUDE_DIRS:-}" ]
case "$MODE" in
    native) [ "$KPM_CFLAGS" = "-Os" ] ;;
    alt) [ "$KPM_CFLAGS" = "-O2" ] ;;
    *) exit 1 ;;
esac
incs=""
old_ifs=$IFS
IFS=:
for d in $KPM_INCLUDE_DIRS; do
    [ -d "$d" ] || exit 1
    incs="$incs -I$d"
done
IFS=$old_ifs
cc $KPM_CFLAGS $incs -x c - -o "build-test.$MODE" <<'SOURCE'
#include "b.h"
int main(void) { return LIBB == 2 ? 0 : 1; }
SOURCE
./"build-test.$MODE"

# Verify that the kpm-generated prelude makes INCLUDE "b.ld" resolvable.
[ -n "${KPM_LINK_PRELUDE:-}" ]
[ -f "$KPM_LINK_PRELUDE" ]
cat > itest.c <<'ITEST'
__attribute__((section(".testfrag"))) int marker = 1;
void _start(void) { for (;;) {} }
ITEST
cat > itest.ld <<'ITEST_LD'
ENTRY(_start)
SECTIONS {
    . = 0x10000;
    INCLUDE "b.ld"
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
}
ITEST_LD
cc -c -ffreestanding $KPM_CFLAGS itest.c -o itest.o
cc -nostdlib -nostartfiles -nodefaultlibs -no-pie $KPM_LDFLAGS \
    -Wl,-T,itest.ld itest.o -o itest
test -f itest

printf 'build:%s:%s:%s\n' "$KPM_TARGET" "$MODE" "$KPM_CFLAGS" > "built.$MODE.$KPM_TARGET"
EOF
    cat > "$ws/run.sh" <<'EOF'
#!/bin/sh
set -eu
[ "$(cat "built.$MODE.$KPM_TARGET")" = "build:$KPM_TARGET:$MODE:$KPM_CFLAGS" ]
printf 'run:%s:%s\n' "$KPM_TARGET" "$MODE" > "ran.$MODE.$KPM_TARGET"
EOF
}

write_workspace() {
    ws="$1"
    source_a="$2"
    source_b="$3"
    mkdir -p "$ws"
    write_targets "$ws"
    cat > "$ws/kpm.toml" <<EOF
[workspace]
name = "testws"
default_target = "native"
targets = ["targets/native.toml", "targets/alt.toml"]
registry = "file://$TMP/registry"

[[package]]
name = "liba"
source = "$source_a"

[[package]]
name = "libb"
source = "$source_b"
EOF
}

say "build fixtures"
make_liba "$TMP/pkgs/liba"
make_libb "$TMP/pkgs/libb"
mkdir -p "$TMP/registry"
cat > "$TMP/registry/index.toml" <<'EOF'
registry_version = 1

[[package]]
name = "liba"
version = "0.1.0"
summary = "Fixture package A."
description = "Fixture package A for registry tests."
license = "MIT"
contract = "liba-abi-1"
repository = "https://example.invalid/liba"
arch = ["any"]
platform = ["any"]
boot = []
dependencies = []
artifacts = ["include/a.h"]

[[package]]
name = "libb"
version = "0.2.0"
summary = "Fixture package B."
description = "Fixture package B for registry tests."
license = "MIT"
contract = "libb-abi-1"
repository = "https://example.invalid/libb"
arch = ["any"]
platform = ["any"]
boot = []
dependencies = ["liba ^0.1"]
artifacts = ["include/b.h", "linker/b.ld"]
EOF
write_workspace "$TMP/ws" "path:../pkgs/liba" "path:../pkgs/libb"

say "sync creates lock and vendor"
(cd "$TMP/ws" && "$KPM" sync)
test -f "$TMP/ws/kpm.lock"
test -f "$TMP/ws/.kpm/vendor/liba/include/a.h"
test -f "$TMP/ws/.kpm/vendor/libb/include/b.h"
grep -q 'source_commit = "' "$TMP/ws/kpm.lock" || fail "missing source_commit"
grep -q 'generator_version = "0.1.0"' "$TMP/ws/kpm.lock" || fail "missing generator version"
grep -Eq 'sha256 = "[0-9a-f]{64}"' "$TMP/ws/kpm.lock" || fail "missing artifact hash"
grep -q 'config_hash = "' "$TMP/ws/kpm.lock" || fail "missing target config hash"

say "doctor accepts a clean sync"
(cd "$TMP/ws" && "$KPM" doctor)

say "tree follows dependencies"
(cd "$TMP/ws" && "$KPM" tree) > "$TMP/tree.out"
grep -q 'libb 0.2.0' "$TMP/tree.out" || fail "tree misses libb"
grep -q 'liba 0.1.0' "$TMP/tree.out" || fail "tree misses liba"
grep -q '`-- liba 0.1.0' "$TMP/tree.out" || fail "tree does not place liba under libb"

say "list and explain read the registry"
(cd "$TMP/ws" && "$KPM" list) > "$TMP/list.out"
grep -q '^liba  *0\.1\.0  *Fixture package A\.' "$TMP/list.out" || fail "list misses liba"
grep -q '^libb  *0\.2\.0  *Fixture package B\.' "$TMP/list.out" || fail "list misses libb"
(cd "$TMP/ws" && "$KPM" explain libb) > "$TMP/explain.out"
grep -q '^libb 0\.2\.0$' "$TMP/explain.out" || fail "explain misses libb version"
grep -q 'dependencies: liba \^0\.1' "$TMP/explain.out" || fail "explain misses libb dependency"
grep -q 'artifacts: include/b\.h, linker/b\.ld' "$TMP/explain.out" || fail "explain misses libb artifacts"
expect_fail "explain of an unknown package" sh -c "cd '$TMP/ws' && '$KPM' explain missing"
grep -q "was not found in the registry" "$TMP/out" || fail "explain wrong error for unknown package"

say "init creates an empty workspace"
rm -rf "$TMP/init-ws"
KPM_REGISTRY="file://$TMP/registry" "$KPM" init "$TMP/init-ws" > "$TMP/init.out"
test -f "$TMP/init-ws/kpm.toml" || fail "init did not create kpm.toml"
test -f "$TMP/init-ws/targets/x86_64-qemu-q35-multiboot1.toml" || \
    fail "init did not create the default target"
test -f "$TMP/init-ws/.gitignore" || fail "init did not create .gitignore"
test -f "$TMP/init-ws/src/main.c" || fail "init did not create src/main.c"
test -f "$TMP/init-ws/src/kb_impl.c" || fail "init did not create src/kb_impl.c"
test -f "$TMP/init-ws/linker/x86_64-qemu-q35-multiboot1.ld" || \
    fail "init did not create a linker script under linker/"
test ! -e "$TMP/init-ws/Makefile" || fail "init unexpectedly created Makefile"
test ! -e "$TMP/init-ws/run.sh" || fail "init unexpectedly created run.sh"
grep -q '^\[build\]' "$TMP/init-ws/targets/x86_64-qemu-q35-multiboot1.toml" || \
    fail "init target has no [build] section"
grep -q 'linker/x86_64-qemu-q35-multiboot1.ld' "$TMP/init-ws/targets/x86_64-qemu-q35-multiboot1.toml" || \
    fail "init target does not point at the linker script"
grep -q 'name = "init-ws"' "$TMP/init-ws/kpm.toml" || fail "init workspace name"
grep -q "registry = \"file://$TMP/registry\"" "$TMP/init-ws/kpm.toml" || \
    fail "init did not record KPM_REGISTRY"
expect_fail "init over an existing workspace" \
    env KPM_REGISTRY="file://$TMP/registry" "$KPM" init "$TMP/init-ws"
grep -q 'already exists' "$TMP/out" || fail "init wrong error for existing workspace"
expect_fail "sync on the empty initialized workspace" \
    sh -c "cd '$TMP/init-ws' && '$KPM' sync"
grep -q 'workspace has no packages' "$TMP/out" || fail "empty sync wrong error"

say "add resolves registry dependencies"
(cd "$TMP/init-ws" && "$KPM" add libb) > "$TMP/add.out"
grep -q 'name = "libb"' "$TMP/init-ws/kpm.toml" || fail "add misses libb"
grep -q 'name = "liba"' "$TMP/init-ws/kpm.toml" || fail "add misses dependency liba"
grep -q 'source = "git:https://example.invalid/libb"' "$TMP/init-ws/kpm.toml" || \
    fail "add derived wrong libb source"
expect_fail "duplicate add" sh -c "cd '$TMP/init-ws' && '$KPM' add libb"
grep -q 'already in the workspace' "$TMP/out" || fail "duplicate add wrong error"

say "add --no-deps adds only the requested package"
rm -rf "$TMP/nodeps-ws"
KPM_REGISTRY="file://$TMP/registry" "$KPM" init "$TMP/nodeps-ws" >/dev/null
(cd "$TMP/nodeps-ws" && "$KPM" add libb --no-deps) >/dev/null
grep -q 'name = "libb"' "$TMP/nodeps-ws/kpm.toml" || fail "no-deps misses libb"
if grep -q 'name = "liba"' "$TMP/nodeps-ws/kpm.toml"; then
    fail "no-deps unexpectedly added liba"
fi

say "add --source adds a local source without the registry"
rm -rf "$TMP/source-ws"
"$KPM" init "$TMP/source-ws" >/dev/null
(cd "$TMP/source-ws" && "$KPM" add liba --source "path:$TMP/pkgs/liba") >/dev/null
grep -q "source = \"path:$TMP/pkgs/liba\"" "$TMP/source-ws/kpm.toml" || \
    fail "explicit source not recorded"

say "init + add + sync works end to end"
rm -rf "$TMP/flow-ws"
"$KPM" init "$TMP/flow-ws" >/dev/null
(cd "$TMP/flow-ws" && "$KPM" add libb --source "path:$TMP/pkgs/libb" && \
    "$KPM" add liba --source "path:$TMP/pkgs/liba") >/dev/null
(cd "$TMP/flow-ws" && "$KPM" sync) >/dev/null
test -f "$TMP/flow-ws/kpm.lock" || fail "flow sync did not write lock"
test -f "$TMP/flow-ws/.kpm/vendor/libb/include/b.h" || fail "flow vendor missing"
(cd "$TMP/flow-ws" && "$KPM" doctor) >/dev/null

say "built-in build compiles and links without build commands"
rm -rf "$TMP/builtin-ws"
mkdir -p "$TMP/builtin-ws/src" "$TMP/builtin-ws/targets"
cat > "$TMP/builtin-ws/src/start.c" <<'EOF'
#include "a.h"
void _start(void)
{
    (void)LIBA;
    for (;;)
        __asm__ volatile("hlt");
}
EOF
cat > "$TMP/builtin-ws/link.ld" <<'EOF'
ENTRY(_start)
SECTIONS { .text : { *(.text .text.*) } }
EOF
cat > "$TMP/builtin-ws/targets/builtin.toml" <<'EOF'
[target]
name = "builtin"
arch = "x86_64"
platform = "qemu-q35"
boot = "multiboot1"

[compile]
cflags = ["-std=gnu11", "-O2", "-ffreestanding", "-fno-builtin", "-fno-pic", "-fno-pie", "-fno-stack-protector", "-mno-red-zone", "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-80387", "-nostdinc"]
ldflags = ["-nostdlib", "-nostartfiles", "-nodefaultlibs", "-no-pie", "-Wl,-e,_start"]

[build]
compiler = "cc"
sources = ["src"]
linker_script = "link.ld"
output = "build/app.bin"

[commands]
run = ["sh", "-c", "test -s build/app.bin"]
EOF
cat > "$TMP/builtin-ws/kpm.toml" <<'EOF'
[workspace]
name = "builtinws"
default_target = "builtin"
targets = ["targets/builtin.toml"]

[[package]]
name = "liba"
source = "path:../pkgs/liba"
EOF
(cd "$TMP/builtin-ws" && "$KPM" sync) >/dev/null
(cd "$TMP/builtin-ws" && "$KPM" build) > "$TMP/builtin-build.out"
test -s "$TMP/builtin-ws/build/app.bin" || fail "built-in build did not produce output"
(cd "$TMP/builtin-ws" && "$KPM" test-matrix) >/dev/null

say "build and run selected target"
(cd "$TMP/ws" && "$KPM" build --target native)
test -f "$TMP/ws/built.native.native" || fail "build marker missing"
(cd "$TMP/ws" && "$KPM" run --target native)
test -f "$TMP/ws/ran.native.native" || fail "run marker missing"

say "test-matrix exercises every target"
(cd "$TMP/ws" && "$KPM" test-matrix)
test -f "$TMP/ws/built.alt.alt" || fail "alt build marker missing"
test -f "$TMP/ws/ran.alt.alt" || fail "alt run marker missing"

say "doctor detects a corrupted vendor artifact"
printf 'broken\n' > "$TMP/ws/.kpm/vendor/liba/include/a.h"
expect_fail "doctor after vendor corruption" sh -c "cd '$TMP/ws' && '$KPM' doctor"
grep -q 'does not match its locked hash' "$TMP/out" || fail "doctor wrong error for vendor corruption"
(cd "$TMP/ws" && "$KPM" sync)
(cd "$TMP/ws" && "$KPM" doctor)

say "doctor and sync detect a target config change"
sed -i '/MODE = "native"/a EXTRA = "1"' "$TMP/ws/targets/native.toml"
expect_fail "doctor after target change" sh -c "cd '$TMP/ws' && '$KPM' doctor"
grep -q 'configuration differs from kpm.lock' "$TMP/out" || fail "doctor wrong error for target change"
expect_fail "sync without update after target change" sh -c "cd '$TMP/ws' && '$KPM' sync"
grep -q 'changed since kpm.lock' "$TMP/out" || fail "sync wrong error for target change"
(cd "$TMP/ws" && "$KPM" sync --update)
(cd "$TMP/ws" && "$KPM" doctor)

say "a committed source change requires --update"
printf '\n# committed edit\n' >> "$TMP/pkgs/libb/gen.sh"
git -C "$TMP/pkgs/libb" add gen.sh
git -C "$TMP/pkgs/libb" -c user.name=test -c user.email=test@example.invalid \
    commit -q -m "change generator"
expect_fail "sync after a source commit" sh -c "cd '$TMP/ws' && '$KPM' sync"
grep -q 'lock expects' "$TMP/out" || fail "sync wrong error for source commit"
(cd "$TMP/ws" && "$KPM" sync --update)
(cd "$TMP/ws" && "$KPM" doctor)

say "sync rejects a dirty locked source"
printf '\n# local edit\n' >> "$TMP/pkgs/libb/gen.sh"
expect_fail "sync on dirty source" sh -c "cd '$TMP/ws' && '$KPM' sync"
grep -q 'uncommitted\|dirty' "$TMP/out" || fail "sync wrong error for dirty source"
git -C "$TMP/pkgs/libb" checkout -- gen.sh
(cd "$TMP/ws" && "$KPM" sync)

say "--allow-dirty records a warning"
printf '\n# unsaved experiment\n' >> "$TMP/pkgs/libb/gen.sh"
expect_fail "update without --allow-dirty" sh -c "cd '$TMP/ws' && '$KPM' sync --update"
(cd "$TMP/ws" && "$KPM" sync --update --allow-dirty)
grep -q 'source_dirty = true' "$TMP/ws/kpm.lock" || fail "dirty lock not recorded"
(cd "$TMP/ws" && "$KPM" doctor) 2>&1 | tee "$TMP/dirty-doctor.out"
grep -q 'dirty source tree' "$TMP/dirty-doctor.out" || fail "doctor did not warn about dirty lock"
git -C "$TMP/pkgs/libb" checkout -- gen.sh
(cd "$TMP/ws" && "$KPM" sync --update)
grep -q 'source_dirty = false' "$TMP/ws/kpm.lock" || fail "clean lock not recorded"

say "git sources are cloned from the locked commit"
git clone -q --bare "$TMP/pkgs/liba" "$TMP/bare-liba.git"
git clone -q --bare "$TMP/pkgs/libb" "$TMP/bare-libb.git"
write_workspace "$TMP/remote-ws" "git:file://$TMP/bare-liba.git" \
    "git:file://$TMP/bare-libb.git"
(cd "$TMP/remote-ws" && "$KPM" sync)
test -d "$TMP/remote-ws/.kpm/sources/liba" || fail "git source cache missing"
test -f "$TMP/remote-ws/.kpm/vendor/libb/include/b.h" || fail "remote vendor missing"
(cd "$TMP/remote-ws" && "$KPM" sync)
(cd "$TMP/remote-ws" && "$KPM" doctor)

say "bash completion lists commands, options and workspace targets"
if command -v bash >/dev/null 2>&1; then
    cat > "$TMP/complete.sh" <<'EOF'
#!/usr/bin/env bash
set -u
source_file=$1
cword=$2
shift 2
COMP_WORDS=("$@")
COMP_CWORD=$cword
COMPREPLY=()
source "$source_file"
_kpm_completion
printf '%s\n' "${COMPREPLY[@]}"
EOF
    comp_out() {
        cword="$1"
        shift
        (cd "$TMP/ws" && KPM_COMPLETION_BIN="$KPM" bash "$TMP/complete.sh" \
            "$REPO_ROOT/completion/kpm.bash" "$cword" "$@")
    }
    comp_out 1 kpm "" > "$TMP/comp-commands.out"
    grep -Fxq 'sync' "$TMP/comp-commands.out" || fail "completion misses sync"
    grep -Fxq 'test-matrix' "$TMP/comp-commands.out" || fail "completion misses test-matrix"
    grep -Fxq 'list' "$TMP/comp-commands.out" || fail "completion misses list"
    grep -Fxq 'explain' "$TMP/comp-commands.out" || fail "completion misses explain"
    grep -Fxq 'init' "$TMP/comp-commands.out" || fail "completion misses init"
    grep -Fxq 'add' "$TMP/comp-commands.out" || fail "completion misses add"
    comp_out 2 kpm sync -- > "$TMP/comp-sync.out"
    grep -Fxq -- '--update' "$TMP/comp-sync.out" || fail "completion misses --update"
    grep -Fxq -- '--allow-dirty' "$TMP/comp-sync.out" || fail "completion misses --allow-dirty"
    comp_out 3 kpm build --target "" > "$TMP/comp-targets.out"
    grep -Fxq 'native' "$TMP/comp-targets.out" || fail "completion misses native target"
    grep -Fxq 'alt' "$TMP/comp-targets.out" || fail "completion misses alt target"
    comp_out 5 kpm -C "$TMP/ws" build --target "" > "$TMP/comp-targets-c.out"
    grep -Fxq 'native' "$TMP/comp-targets-c.out" || fail "completion misses -C target"
    comp_out 2 kpm build --target=n > "$TMP/comp-target-prefix.out"
    grep -Fxq -- '--target=native' "$TMP/comp-target-prefix.out" ||
        fail "completion misses --target=native prefix"
else
    echo "bash not installed; skipping completion tests"
fi

say "PASS"
