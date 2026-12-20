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

[build]
cflags = ["-DLIBA_PKG=1"]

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

[build]
cflags = ["-DLIBB_PKG=1"]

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

make_tree_pkg() {
    repo="$1"
    name="$2"
    version="$3"
    contract="$4"
    shift 4
    make_repo "$repo"
    mkdir -p "$repo/include"
    printf '/* %s */\n' "$name" > "$repo/include/$name.h"
    {
        cat <<EOF
[package]
name = "$name"
version = "$version"
license = "MIT"
contract = "$contract"
repository = "https://example.invalid/$name"
include = ["include"]

[support]
arch = ["any"]
platform = ["any"]

[[artifact]]
from = "include/$name.h"
to = "include/$name.h"
EOF
        for dep in "$@"; do
            dep_name=${dep%%:*}
            dep_version=${dep#*:}
            cat <<EOF

[[dependency]]
name = "$dep_name"
version = "$dep_version"
EOF
        done
    } > "$repo/kpackage.toml"
    git_commit "$repo"
}

write_versioned_pkg_version() {
    repo="$1"
    name="$2"
    version="$3"
    dep="$4"
    mkdir -p "$repo/include"
    printf '/* %s %s */\n' "$name" "$version" > "$repo/include/$name.h"
    {
        cat <<EOF
[package]
name = "$name"
version = "$version"
license = "MIT"
contract = "$name-abi-1"
repository = "https://example.invalid/$name"
include = ["include"]

[support]
arch = ["any"]
platform = ["any"]

[[artifact]]
from = "include/$name.h"
to = "include/$name.h"
EOF
        if [ -n "$dep" ]; then
            dep_name=${dep%%:*}
            dep_version=${dep#*:}
            cat <<EOF

[[dependency]]
name = "$dep_name"
version = "$dep_version"
EOF
        fi
    } > "$repo/kpackage.toml"
}

make_versioned_pkg() {
    repo="$1"
    name="$2"
    version_a="$3"
    dep_a="$4"
    version_b="$5"
    dep_b="$6"

    make_repo "$repo"
    write_versioned_pkg_version "$repo" "$name" "$version_a" "$dep_a"
    git_commit "$repo"
    git -C "$repo" tag "v$version_a"
    write_versioned_pkg_version "$repo" "$name" "$version_b" "$dep_b"
    git_commit "$repo"
    git -C "$repo" tag "v$version_b"
}

write_targets() {
    ws="$1"
    mkdir -p "$ws/targets" "$ws/src"
    cat > "$ws/src/main.c" <<'EOF'
void _start(void)
{
    for (;;) {
    }
}
EOF
    cat > "$ws/targets/native.toml" <<'EOF'
[target]
name = "native"
arch = "x86_64"
platform = "test"
boot = "none"

[config]
MODE = "native"

[toolchain]
cc = "cc"
objcopy = "objcopy"

[[compile_profile]]
name = "base"
cflags = ["-std=gnu11", "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-pic", "-fno-pie", "-nostdlib", "-mno-red-zone", "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-80387", "-nostdinc"]

[[compile_group]]
name = "main"
sources = ["src/main.c"]
profile = "base"

[[link_target]]
name = "app"
inputs = ["main"]
ldflags = ["-nostdlib", "-nostartfiles", "-nodefaultlibs", "-no-pie", "-Wl,-e,_start"]
output = "build/app.native"
format = "elf"

[commands]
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

[toolchain]
cc = "cc"
objcopy = "objcopy"

[[compile_profile]]
name = "base"
cflags = ["-std=gnu11", "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-pic", "-fno-pie", "-nostdlib", "-mno-red-zone", "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-80387", "-nostdinc"]

[[compile_group]]
name = "main"
sources = ["src/main.c"]
profile = "base"

[[link_target]]
name = "app"
inputs = ["main"]
ldflags = ["-nostdlib", "-nostartfiles", "-nodefaultlibs", "-no-pie", "-Wl,-e,_start"]
output = "build/app.alt"
format = "elf"

[commands]
run = ["sh", "run.sh"]
EOF
    cat > "$ws/run.sh" <<'EOF'
#!/bin/sh
set -eu
[ -n "${MODE:-}" ]
[ -n "${KPM_TARGET:-}" ]
test -s "build/app.$MODE"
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

write_tree_workspace() {
    ws="$1"
    mkdir -p "$ws"
    write_targets "$ws"
    cat > "$ws/kpm.toml" <<EOF
[workspace]
name = "treetest"
default_target = "native"
targets = ["targets/native.toml", "targets/alt.toml"]
registry = "file://$TMP/registry"

[[package]]
name = "liba"
source = "path:$TMP/pkgs/liba"

[[package]]
name = "libb"
source = "path:$TMP/pkgs/libb"

[[package]]
name = "libc"
source = "path:$TMP/pkgs/libc"

[[package]]
name = "libd"
source = "path:$TMP/pkgs/libd"

[[package]]
name = "libf"
source = "path:$TMP/pkgs/libf"
EOF
}

write_mv_workspace() {
    ws="$1"
    mkdir -p "$ws"
    write_targets "$ws"
    cat > "$ws/kpm.toml" <<EOF
[workspace]
name = "mvws"
default_target = "native"
targets = ["targets/native.toml", "targets/alt.toml"]
registry = "file://$TMP/registry-mv"
EOF
}

say "build fixtures"
make_liba "$TMP/pkgs/liba"
make_libb "$TMP/pkgs/libb"
make_versioned_pkg "$TMP/pkgs/libv" libv 0.1.0 "" 0.2.0 ""
make_versioned_pkg "$TMP/pkgs/libtop" libtop 0.1.0 "libv:^0.1" \
    0.2.0 "libv:^0.2"
make_repo "$TMP/pkgs/libgen"
mkdir -p "$TMP/pkgs/libgen/include"
cat > "$TMP/pkgs/libgen/kpackage.toml" <<'EOF'
[package]
name = "libgen"
version = "0.1.0"
license = "MIT"
contract = "libgen-abi-1"
repository = "https://example.invalid/libgen"
include = ["include"]

[generate]
argv = ["sh", "gen.sh"]
version = "0.1.0"

[support]
arch = ["any"]
platform = ["any"]

[[artifact]]
from = "build/generated.h"
to = "include/libgen.h"

[[dependency]]
name = "libv"
version = "^0.2"
EOF
cat > "$TMP/pkgs/libgen/gen.sh" <<'EOF'
set -eu
mkdir -p build
{
    echo "/* generated from libv */"
    cat ../libv/include/libv.h
} > build/generated.h
EOF
touch "$TMP/pkgs/libgen/include/.keep"
git_commit "$TMP/pkgs/libgen"
git -C "$TMP/pkgs/libgen" tag v0.1.0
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
mkdir -p "$TMP/registry-mv"
cat > "$TMP/registry-mv/index.toml" <<EOF
registry_version = 1

[[package]]
name = "libv"
version = "0.2.0"
summary = "Versioned fixture library."
license = "MIT"
contract = "libv-abi-1"
repository = "file://$TMP/pkgs/libv"
ref = "v0.2.0"
arch = ["any"]
platform = ["any"]
boot = []
dependencies = []
artifacts = ["include/libv.h"]

[[package]]
name = "libv"
version = "0.1.0"
summary = "Versioned fixture library."
license = "MIT"
contract = "libv-abi-1"
repository = "file://$TMP/pkgs/libv"
ref = "v0.1.0"
arch = ["any"]
platform = ["any"]
boot = []
dependencies = []
artifacts = ["include/libv.h"]

[[package]]
name = "libtop"
version = "0.2.0"
summary = "Versioned fixture consumer."
license = "MIT"
contract = "libtop-abi-1"
repository = "file://$TMP/pkgs/libtop"
ref = "v0.2.0"
arch = ["any"]
platform = ["any"]
boot = []
dependencies = ["libv ^0.2"]
artifacts = ["include/libtop.h"]

[[package]]
name = "libtop"
version = "0.1.0"
summary = "Versioned fixture consumer."
license = "MIT"
contract = "libtop-abi-1"
repository = "file://$TMP/pkgs/libtop"
ref = "v0.1.0"
arch = ["any"]
platform = ["any"]
boot = []
dependencies = ["libv ^0.1"]
artifacts = ["include/libtop.h"]

[[package]]
name = "libgen"
version = "0.1.0"
summary = "Generated fixture consumer."
license = "MIT"
contract = "libgen-abi-1"
repository = "file://$TMP/pkgs/libgen"
ref = "v0.1.0"
arch = ["any"]
platform = ["any"]
boot = []
dependencies = ["libv ^0.2"]
artifacts = ["include/libgen.h"]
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

say "tree rendering handles siblings, last roots, and repeated dependencies"
make_tree_pkg "$TMP/pkgs/libc" libc 0.3.0 libc-abi-1 "liba:^0.1"
make_tree_pkg "$TMP/pkgs/libd" libd 0.4.0 libd-abi-1 "liba:^0.1"
make_tree_pkg "$TMP/pkgs/libf" libf 0.6.0 libf-abi-1 \
    "liba:^0.1" "libb:^0.2"
write_tree_workspace "$TMP/tree-ws"
(cd "$TMP/tree-ws" && "$KPM" sync) > "$TMP/tree-sync.out"
(cd "$TMP/tree-ws" && "$KPM" tree) > "$TMP/tree-format.out"
cat > "$TMP/tree-format.expected" <<'EOF'
workspace treetest
|-- libc 0.3.0 [libc-abi-1]
|   `-- liba 0.1.0 [liba-abi-1]
|-- libd 0.4.0 [libd-abi-1]
|   `-- liba 0.1.0 (already shown)
`-- libf 0.6.0 [libf-abi-1]
    |-- liba 0.1.0 (already shown)
    `-- libb 0.2.0 [libb-abi-1]
        `-- liba 0.1.0 (already shown)
EOF
if ! diff -u "$TMP/tree-format.expected" "$TMP/tree-format.out"; then
    fail "tree rendering is incorrect"
fi

say "multi-version registry lists the highest version by default"
write_mv_workspace "$TMP/mv-ws"
(cd "$TMP/mv-ws" && "$KPM" list) > "$TMP/mv-list.out"
grep -q '^libtop  *0\.2\.0  *Versioned fixture consumer\.' "$TMP/mv-list.out" || \
    fail "multi-version list misses libtop highest"
grep -q '^libv  *0\.2\.0  *Versioned fixture library\.' "$TMP/mv-list.out" || \
    fail "multi-version list misses libv highest"
if grep -q '^libv  *0\.1\.0  ' "$TMP/mv-list.out"; then
    fail "multi-version list shows a non-highest version by default"
fi
(cd "$TMP/mv-ws" && "$KPM" list --all) > "$TMP/mv-list-all.out"
grep -q '^libtop  *0\.2\.0  ' "$TMP/mv-list-all.out" || \
    fail "list --all misses libtop 0.2.0"
grep -q '^libtop  *0\.1\.0  ' "$TMP/mv-list-all.out" || \
    fail "list --all misses libtop 0.1.0"
grep -q '^libv  *0\.2\.0  ' "$TMP/mv-list-all.out" || \
    fail "list --all misses libv 0.2.0"
grep -q '^libv  *0\.1\.0  ' "$TMP/mv-list-all.out" || \
    fail "list --all misses libv 0.1.0"

(cd "$TMP/mv-ws" && "$KPM" info libv) > "$TMP/mv-info.out"
grep -q '^libv 0\.2\.0$' "$TMP/mv-info.out" || \
    fail "info default misses highest version"
grep -q '^  ref: v0\.2\.0$' "$TMP/mv-info.out" || fail "info misses ref"
if grep -q '^libv 0\.1\.0$' "$TMP/mv-info.out"; then
    fail "info default shows an older version"
fi
(cd "$TMP/mv-ws" && "$KPM" info libv --all) > "$TMP/mv-info-all.out"
grep -q '^libv 0\.2\.0$' "$TMP/mv-info-all.out" || \
    fail "info --all misses libv 0.2.0"
grep -q '^libv 0\.1\.0$' "$TMP/mv-info-all.out" || \
    fail "info --all misses libv 0.1.0"
(cd "$TMP/mv-ws" && "$KPM" info libv@0.1.0) > "$TMP/mv-info-old.out"
grep -q '^libv 0\.1\.0$' "$TMP/mv-info-old.out" || \
    fail "info NAME@VERSION misses libv 0.1.0"
if grep -q '^libv 0\.2\.0$' "$TMP/mv-info-old.out"; then
    fail "info NAME@VERSION showed the wrong version"
fi

say "add selects versions and updates existing packages"
(cd "$TMP/mv-ws" && "$KPM" add libv) > "$TMP/mv-add.out"
grep -q 'kpm: added libv' "$TMP/mv-add.out" || fail "add did not report libv"
grep -q 'source = "git:file://.*#v0\.2\.0"' "$TMP/mv-ws/kpm.toml" || \
    fail "add did not pin highest version"
(cd "$TMP/mv-ws" && "$KPM" sync) > "$TMP/mv-sync.out"
grep -q 'libv 0\.2\.0' "$TMP/mv-ws/.kpm/vendor/libv/include/libv.h" || \
    fail "sync did not materialize libv 0.2.0"
(cd "$TMP/mv-ws" && "$KPM" add libv@0.1.0) > "$TMP/mv-update.out"
grep -q 'kpm: updated libv' "$TMP/mv-update.out" || \
    fail "add did not update existing libv"
test "$(grep -c 'name = "libv"' "$TMP/mv-ws/kpm.toml")" -eq 1 || \
    fail "version update duplicated the package entry"
grep -q 'source = "git:file://.*#v0\.1\.0"' "$TMP/mv-ws/kpm.toml" || \
    fail "version update did not rewrite the source"
(cd "$TMP/mv-ws" && "$KPM" sync --update) > "$TMP/mv-update-sync.out"
grep -q 'libv 0\.1\.0' "$TMP/mv-ws/.kpm/vendor/libv/include/libv.h" || \
    fail "sync did not materialize updated libv 0.1.0"

say "add resolves multi-version dependencies and version constraints"
write_mv_workspace "$TMP/mv-dep-ws"
(cd "$TMP/mv-dep-ws" && "$KPM" add libtop) > "$TMP/mv-dep-add.out"
grep -q 'name = "libtop"' "$TMP/mv-dep-ws/kpm.toml" || fail "dependency add misses libtop"
grep -q 'name = "libv"' "$TMP/mv-dep-ws/kpm.toml" || fail "dependency add misses libv"
grep -q 'source = "git:file://.*libtop#v0\.2\.0"' "$TMP/mv-dep-ws/kpm.toml" || \
    fail "libtop did not select 0.2.0"
grep -q 'source = "git:file://.*libv#v0\.2\.0"' "$TMP/mv-dep-ws/kpm.toml" || \
    fail "libtop dependency did not select libv 0.2.0"
(cd "$TMP/mv-dep-ws" && "$KPM" sync) > "$TMP/mv-dep-sync.out"
grep -q 'libtop 0\.2\.0' "$TMP/mv-dep-ws/.kpm/vendor/libtop/include/libtop.h" || \
    fail "libtop 0.2.0 was not materialized"
grep -q 'libv 0\.2\.0' "$TMP/mv-dep-ws/.kpm/vendor/libv/include/libv.h" || \
    fail "libv 0.2.0 dependency was not materialized"

write_mv_workspace "$TMP/mv-low-ws"
(cd "$TMP/mv-low-ws" && "$KPM" add libtop@0.1.0) > "$TMP/mv-low-add.out"
grep -q 'source = "git:file://.*libtop#v0\.1\.0"' "$TMP/mv-low-ws/kpm.toml" || \
    fail "explicit libtop version was not selected"
grep -q 'source = "git:file://.*libv#v0\.1\.0"' "$TMP/mv-low-ws/kpm.toml" || \
    fail "old libtop dependency did not select libv 0.1.0"

write_mv_workspace "$TMP/mv-constraint-ws"
(cd "$TMP/mv-constraint-ws" && "$KPM" add libv --version '^0.1') > "$TMP/mv-constraint.out"
grep -q 'source = "git:file://.*libv#v0\.1\.0"' "$TMP/mv-constraint-ws/kpm.toml" || \
    fail "add --version constraint did not select matching version"

say "sync acquires dependency sources before generators"
write_mv_workspace "$TMP/mv-gen-ws"
(cd "$TMP/mv-gen-ws" && "$KPM" add libgen) > "$TMP/mv-gen-add.out"
grep -q 'source = "git:file://.*libgen#v0\.1\.0"' "$TMP/mv-gen-ws/kpm.toml" || \
    fail "generator consumer version was not selected"
grep -q 'source = "git:file://.*libv#v0\.2\.0"' "$TMP/mv-gen-ws/kpm.toml" || \
    fail "generator consumer dependency was not selected"
line_gen=$(grep -n 'name = "libgen"' "$TMP/mv-gen-ws/kpm.toml" | cut -d: -f1)
line_v=$(grep -n 'name = "libv"' "$TMP/mv-gen-ws/kpm.toml" | cut -d: -f1)
test "$line_gen" -lt "$line_v" || \
    fail "generator consumer should precede its dependency in the fixture"
(cd "$TMP/mv-gen-ws" && "$KPM" sync) > "$TMP/mv-gen-sync.out"
test -f "$TMP/mv-gen-ws/.kpm/vendor/libgen/include/libgen.h" || \
    fail "generator did not produce libgen artifact"
grep -q 'libv 0\.2\.0' "$TMP/mv-gen-ws/.kpm/vendor/libgen/include/libgen.h" || \
    fail "generator could not read the dependency source"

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
test ! -e "$TMP/init-ws/src/kb_impl.c" || \
    fail "init unexpectedly created a package implementation wrapper"
test -f "$TMP/init-ws/linker/x86_64-qemu-q35-multiboot1.ld" || \
    fail "init did not create a linker script under linker/"
test ! -e "$TMP/init-ws/Makefile" || fail "init unexpectedly created Makefile"
test ! -e "$TMP/init-ws/run.sh" || fail "init unexpectedly created run.sh"
grep -q '^\[toolchain\]' "$TMP/init-ws/targets/x86_64-qemu-q35-multiboot1.toml" || \
    fail "init target has no [toolchain] section"
grep -q '^\[\[compile_profile\]\]' "$TMP/init-ws/targets/x86_64-qemu-q35-multiboot1.toml" || \
    fail "init target has no compile profile"
grep -q '^\[\[compile_group\]\]' "$TMP/init-ws/targets/x86_64-qemu-q35-multiboot1.toml" || \
    fail "init target has no compile group"
grep -q '^\[\[link_target\]\]' "$TMP/init-ws/targets/x86_64-qemu-q35-multiboot1.toml" || \
    fail "init target has no link target"
if grep -q '^\[build\]' "$TMP/init-ws/targets/x86_64-qemu-q35-multiboot1.toml"; then
    fail "init target unexpectedly uses the frozen [build] prototype"
fi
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

say "setup installs local musl toolchains and shell environment"
rm -rf "$TMP/setup-home" "$TMP/setup-cache" "$TMP/setup-source" "$TMP/setup-work"
mkdir -p "$TMP/setup-home" "$TMP/setup-cache" "$TMP/setup-source" \
    "$TMP/setup-work/x86_64-linux-musl-cross/bin" \
    "$TMP/setup-work/aarch64-linux-musl-cross/bin" \
    "$TMP/setup-work/riscv64-linux-musl-cross/bin"
printf '#!/bin/sh\nexit 0\n' > "$TMP/setup-work/x86_64-linux-musl-cross/bin/x86_64-linux-musl-gcc"
printf '#!/bin/sh\nexit 0\n' > "$TMP/setup-work/aarch64-linux-musl-cross/bin/aarch64-linux-musl-gcc"
printf '#!/bin/sh\nexit 0\n' > "$TMP/setup-work/riscv64-linux-musl-cross/bin/riscv64-linux-musl-gcc"
chmod +x "$TMP/setup-work/x86_64-linux-musl-cross/bin/x86_64-linux-musl-gcc"
chmod +x "$TMP/setup-work/aarch64-linux-musl-cross/bin/aarch64-linux-musl-gcc"
chmod +x "$TMP/setup-work/riscv64-linux-musl-cross/bin/riscv64-linux-musl-gcc"
tar -C "$TMP/setup-work" -czf "$TMP/setup-source/x86_64-linux-musl-cross.tgz" \
    x86_64-linux-musl-cross
tar -C "$TMP/setup-work" -czf "$TMP/setup-source/aarch64-linux-musl-cross.tgz" \
    aarch64-linux-musl-cross
tar -C "$TMP/setup-work" -czf "$TMP/setup-source/riscv64-linux-musl-cross.tgz" \
    riscv64-linux-musl-cross
env -u KPM_CONFIG_DIR -u KPM_CACHE_DIR -u KPM_TOOLCHAIN_SOURCE \
    -u XDG_CONFIG_HOME -u XDG_CACHE_HOME \
    HOME="$TMP/setup-home" SHELL=/bin/bash "$KPM" setup \
    --cache "$TMP/setup-cache" --toolchains x86_64,aarch64 \
    --toolchain-source "$TMP/setup-source" --qemu skip \
    --write-env --shell-rc "$TMP/setup-home/.bashrc" \
    > "$TMP/setup.out"
test -x "$TMP/setup-cache/toolchains/x86_64-linux-musl-cross/bin/x86_64-linux-musl-gcc" || \
    fail "setup did not install x86_64 toolchain"
test -x "$TMP/setup-cache/toolchains/aarch64-linux-musl-cross/bin/aarch64-linux-musl-gcc" || \
    fail "setup did not install aarch64 toolchain"
grep -Fq "cache_dir = \"$TMP/setup-cache\"" "$TMP/setup-home/.config/kpm/config.toml" || \
    fail "setup config misses cache"
grep -Fq 'toolchains = ["x86_64", "aarch64"]' "$TMP/setup-home/.config/kpm/config.toml" || \
    fail "setup config misses toolchains"
grep -Fq "KPM_CACHE_DIR='$TMP/setup-cache'" "$TMP/setup-home/.config/kpm/env.sh" || \
    fail "setup env misses cache"
grep -Fq "toolchains/x86_64-linux-musl-cross/bin" "$TMP/setup-home/.config/kpm/env.sh" || \
    fail "setup env misses toolchain PATH"
grep -Fq "$TMP/setup-home/.config/kpm/env.sh" "$TMP/setup-home/.bashrc" || \
    fail "setup did not update shell profile"
env -u KPM_CONFIG_DIR -u KPM_CACHE_DIR -u KPM_TOOLCHAIN_SOURCE \
    -u XDG_CONFIG_HOME -u XDG_CACHE_HOME \
    HOME="$TMP/setup-home" SHELL=/bin/bash "$KPM" setup \
    --cache "$TMP/setup-cache" --toolchains x86_64,aarch64 \
    --toolchain-source "$TMP/setup-source" --qemu skip \
    --write-env --shell-rc "$TMP/setup-home/.bashrc" \
    > "$TMP/setup2.out"
[ "$(grep -c '^# kpm setup$' "$TMP/setup-home/.bashrc")" -eq 1 ] || \
    fail "setup duplicated the shell profile source line"
grep -q 'already installed' "$TMP/setup2.out" || \
    fail "setup did not reuse installed toolchains"

say "setup defaults to the host architecture toolchain"
HOST_ARCH=
case "$(uname -m)" in
    x86_64|amd64) HOST_ARCH=x86_64 ;;
    aarch64|arm64) HOST_ARCH=aarch64 ;;
    riscv64) HOST_ARCH=riscv64 ;;
esac
if [ -n "$HOST_ARCH" ]; then
    rm -rf "$TMP/setup-host-home" "$TMP/setup-host-cache"
    mkdir -p "$TMP/setup-host-home"
    env -u KPM_CONFIG_DIR -u KPM_CACHE_DIR -u KPM_TOOLCHAIN_SOURCE \
        -u XDG_CONFIG_HOME -u XDG_CACHE_HOME \
        HOME="$TMP/setup-host-home" SHELL=/bin/bash "$KPM" setup \
        --cache "$TMP/setup-host-cache" \
        --toolchain-source "$TMP/setup-source" --qemu skip --no-write-env \
        > "$TMP/setup-host.out"
    test -x "$TMP/setup-host-cache/toolchains/$HOST_ARCH-linux-musl-cross/bin/$HOST_ARCH-linux-musl-gcc" || \
        fail "setup did not install the host architecture toolchain"
    grep -Fq "toolchains = [\"$HOST_ARCH\"]" \
        "$TMP/setup-host-home/.config/kpm/config.toml" || \
        fail "setup did not default to the host architecture"
    grep -q 'host architecture:' "$TMP/setup-host.out" || \
        fail "setup did not report the host architecture"
fi

say "setup accepts host as an explicit toolchain selector"
if [ -n "$HOST_ARCH" ]; then
    rm -rf "$TMP/setup-host2-home" "$TMP/setup-host2-cache"
    mkdir -p "$TMP/setup-host2-home"
    env -u KPM_CONFIG_DIR -u KPM_CACHE_DIR -u KPM_TOOLCHAIN_SOURCE \
        -u XDG_CONFIG_HOME -u XDG_CACHE_HOME \
        HOME="$TMP/setup-host2-home" SHELL=/bin/bash "$KPM" setup \
        --cache "$TMP/setup-host2-cache" --toolchains host \
        --toolchain-source "$TMP/setup-source" --qemu skip --no-write-env \
        > "$TMP/setup-host2.out"
    grep -Fq "toolchains = [\"$HOST_ARCH\"]" \
        "$TMP/setup-host2-home/.config/kpm/config.toml" || \
        fail "setup --toolchains host did not select the host architecture"
fi

say "setup auto-detects the shell startup file"
rm -rf "$TMP/setup-auto-home" "$TMP/setup-auto-cache"
mkdir -p "$TMP/setup-auto-home"
env -u KPM_CONFIG_DIR -u KPM_CACHE_DIR -u KPM_TOOLCHAIN_SOURCE \
    -u XDG_CONFIG_HOME -u XDG_CACHE_HOME \
    HOME="$TMP/setup-auto-home" SHELL=/bin/bash "$KPM" setup \
    --cache "$TMP/setup-auto-cache" --toolchains none --qemu skip \
    --write-env > "$TMP/setup-auto.out"
grep -Fq "$TMP/setup-auto-home/.config/kpm/env.sh" \
    "$TMP/setup-auto-home/.bashrc" || \
    fail "setup did not auto-detect the bash startup file"

say "setup downloads toolchains from musl.cc"
rm -rf "$TMP/setup-download-cache" "$TMP/setup-home2" "$TMP/setup-bin"
mkdir -p "$TMP/setup-home2" "$TMP/setup-download-cache" "$TMP/setup-bin"
cat > "$TMP/setup-bin/curl" <<'EOF'
#!/bin/sh
set -eu
out=
while [ "$#" -gt 0 ]; do
    if [ "$1" = "-o" ]; then
        out=$2
        shift 2
    else
        shift
    fi
done
[ -n "$out" ]
cp "$FAKE_TOOLCHAIN_TAR" "$out"
EOF
chmod +x "$TMP/setup-bin/curl"
env -u KPM_CONFIG_DIR -u KPM_CACHE_DIR -u KPM_TOOLCHAIN_SOURCE \
    -u XDG_CONFIG_HOME -u XDG_CACHE_HOME \
    HOME="$TMP/setup-home2" SHELL=/bin/bash \
    PATH="$TMP/setup-bin:$PATH" \
    FAKE_TOOLCHAIN_TAR="$TMP/setup-source/x86_64-linux-musl-cross.tgz" \
    "$KPM" setup --cache "$TMP/setup-download-cache" --toolchains x86_64 \
    --qemu skip --no-write-env > "$TMP/setup-download.out"
grep -q 'downloading https://musl.cc/x86_64-linux-musl-cross.tgz' "$TMP/setup-download.out" || \
    fail "setup did not use the musl.cc URL"
test -x "$TMP/setup-download-cache/toolchains/x86_64-linux-musl-cross/bin/x86_64-linux-musl-gcc" || \
    fail "setup download did not install toolchain"

say "setup installs missing QEMU packages via apt-get"
rm -rf "$TMP/setup-qemu-bin" "$TMP/setup-qemu-cache" "$TMP/setup-qemu-home"
mkdir -p "$TMP/setup-qemu-bin" "$TMP/setup-qemu-cache" "$TMP/setup-qemu-home"
ln -s "$(command -v tar)" "$TMP/setup-qemu-bin/tar"
ln -s "$(command -v gzip)" "$TMP/setup-qemu-bin/gzip"
cat > "$TMP/setup-qemu-bin/sudo" <<'EOF'
#!/bin/sh
set -eu
exec "$@"
EOF
cat > "$TMP/setup-qemu-bin/apt-get" <<'EOF'
#!/bin/sh
set -eu
case " $* " in
    *" install "*)
        dir=${0%/*}
        : > "$dir/qemu-system-x86_64"
        /bin/chmod +x "$dir/qemu-system-x86_64"
        ;;
esac
exit 0
EOF
chmod +x "$TMP/setup-qemu-bin/sudo" "$TMP/setup-qemu-bin/apt-get"
env -u KPM_CONFIG_DIR -u KPM_CACHE_DIR -u KPM_TOOLCHAIN_SOURCE \
    -u XDG_CONFIG_HOME -u XDG_CACHE_HOME \
    HOME="$TMP/setup-qemu-home" SHELL=/bin/bash \
    PATH="$TMP/setup-qemu-bin" \
    "$KPM" setup --cache "$TMP/setup-qemu-cache" --toolchains x86_64 \
    --toolchain-source "$TMP/setup-source" --qemu apt --no-write-env \
    > "$TMP/setup-qemu.out"
grep -q 'installing QEMU via apt-get' "$TMP/setup-qemu.out" || \
    fail "setup did not invoke apt-get for QEMU"
test -x "$TMP/setup-qemu-bin/qemu-system-x86_64" || \
    fail "fake apt-get did not install QEMU"

say "the target [build] prototype is rejected"
rm -rf "$TMP/builtin-ws"
mkdir -p "$TMP/builtin-ws/targets"
cat > "$TMP/builtin-ws/targets/builtin.toml" <<'EOF'
[target]
name = "builtin"
arch = "x86_64"
platform = "qemu-q35"
boot = "multiboot1"

[build]
compiler = "cc"
sources = ["src"]
output = "build/app.bin"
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
expect_fail "target with [build]" sh -c "cd '$TMP/builtin-ws' && '$KPM' sync"
grep -q 'unsupported section \[build\]' "$TMP/out" || \
    fail "target [build] wrong error"

say "target [compile] is rejected"
rm -rf "$TMP/compile-ws"
mkdir -p "$TMP/compile-ws/targets"
cat > "$TMP/compile-ws/targets/compile.toml" <<'EOF'
[target]
name = "compile"
arch = "x86_64"
platform = "test"
boot = "none"

[compile]
cflags = ["-O2"]

[commands]
run = ["true"]
EOF
cat > "$TMP/compile-ws/kpm.toml" <<'EOF'
[workspace]
name = "compilews"
default_target = "compile"
targets = ["targets/compile.toml"]

[[package]]
name = "liba"
source = "path:../pkgs/liba"
EOF
expect_fail "target [compile]" sh -c "cd '$TMP/compile-ws' && '$KPM' sync"
grep -q 'unsupported section \[compile\]' "$TMP/out" || \
    fail "target [compile] wrong error"

say "target [commands].build is rejected"
rm -rf "$TMP/external-build-ws"
mkdir -p "$TMP/external-build-ws/targets"
cat > "$TMP/external-build-ws/targets/external.toml" <<'EOF'
[target]
name = "external"
arch = "x86_64"
platform = "test"
boot = "none"

[commands]
build = ["make"]
run = ["true"]
EOF
cat > "$TMP/external-build-ws/kpm.toml" <<'EOF'
[workspace]
name = "externalws"
default_target = "external"
targets = ["targets/external.toml"]

[[package]]
name = "liba"
source = "path:../pkgs/liba"
EOF
expect_fail "target [commands].build" sh -c "cd '$TMP/external-build-ws' && '$KPM' sync"
grep -q 'unsupported key \[commands\].build' "$TMP/out" || \
    fail "target [commands].build wrong error"

say "plan prints per-group compile flags and multiple link outputs"
rm -rf "$TMP/plan-ws"
mkdir -p "$TMP/plan-ws/targets" "$TMP/plan-ws/src/include"
cat > "$TMP/plan-ws/kpm.toml" <<'EOF'
[workspace]
name = "planws"
default_target = "plan"
targets = ["targets/plan.toml"]

[[package]]
name = "liba"
source = "path:../pkgs/liba"

[[package]]
name = "libb"
source = "path:../pkgs/libb"
EOF
cat > "$TMP/plan-ws/targets/plan.toml" <<'EOF'
[target]
name = "plan"
arch = "x86_64"
platform = "qemu-q35"
boot = "multiboot1"

[config]
SMP = "4"

[toolchain]
cc = "cc"
ar = "ar"
objcopy = "objcopy"

[[compile_profile]]
name = "base"
cflags = ["-O2", "-DCOMMON=1", "-DCPU=$(SMP)"]

[[compile_group]]
name = "kb"
sources = ["src/kb_impl.c"]
deps = ["liba"]
profile = "base"
cflags = ["-DKB_GROUP=1"]
include = ["src/include"]

[[compile_group]]
name = "kt"
sources = ["src/kt_impl.c"]
deps = ["libb"]
profile = "base"
cflags = ["-DKT_GROUP=1"]

[[compile_group]]
name = "km"
sources = ["src/km_impl.c"]
deps = ["liba"]
profile = "base"
cflags = ["-DKM_GROUP=1"]

[[compile_group]]
name = "ks"
sources = ["src/ks_impl.c"]
deps = ["libb"]
profile = "base"
cflags = ["-DKS_GROUP=1"]

[[compile_group]]
name = "user"
sources = ["src/user.c"]
profile = "base"
cflags = ["-fPIE"]

[[compile_group]]
name = "user_elf"
sources = ["src/user_elf.S"]
profile = "base"
needs = ["user"]

[[archive]]
name = "kb_lib"
inputs = ["kb"]
output = "build/libkb.a"

[[link_target]]
name = "kernel"
inputs = ["-Wl,--start-group", "kb_lib", "kt", "km", "ks", "user_elf", "-Wl,--end-group"]
ldflags = ["-Wl,-z,noexecstack"]
linker_script = "kernel.ld"
output = "build/kernel.bin"

[[link_target]]
name = "user"
inputs = ["user"]
ldflags = ["-static-pie"]
linker_script = "user.ld"
format = "elf"
output = "build/user.elf"
EOF
for f in kb_impl kt_impl km_impl ks_impl user; do
    printf 'int %s_symbol;\n' "$f" > "$TMP/plan-ws/src/$f.c"
done
printf 'int user_elf_symbol;\n' > "$TMP/plan-ws/src/user_elf.S"
cat > "$TMP/plan-ws/kernel.ld" <<'EOF'
ENTRY(_start)
SECTIONS { .text : { *(.text .text.*) } }
EOF
cat > "$TMP/plan-ws/user.ld" <<'EOF'
ENTRY(_start)
SECTIONS { .text : { *(.text .text.*) } }
EOF
(cd "$TMP/plan-ws" && "$KPM" sync) >/dev/null
(cd "$TMP/plan-ws" && "$KPM" plan) > "$TMP/plan.out"
grep -Fxq '# kpm plan: target plan' "$TMP/plan.out" || fail "plan misses target header"
grep -Fxq '# kpm plan: compile group kb' "$TMP/plan.out" || fail "plan misses kb group"
grep -Fxq '# kpm plan: compile group kt' "$TMP/plan.out" || fail "plan misses kt group"
grep -Fxq '# kpm plan: compile group km' "$TMP/plan.out" || fail "plan misses km group"
grep -Fxq '# kpm plan: compile group ks' "$TMP/plan.out" || fail "plan misses ks group"
grep -Fxq '# kpm plan: compile group user' "$TMP/plan.out" || fail "plan misses user group"
grep -Fxq '# kpm plan: compile group user_elf' "$TMP/plan.out" || fail "plan misses user_elf group"
grep -Fxq '# kpm plan: archive kb_lib' "$TMP/plan.out" || fail "plan misses kb_lib archive"
grep -Fxq '# kpm plan: link target kernel' "$TMP/plan.out" || fail "plan misses kernel link"
grep -Fxq '# kpm plan: link target user' "$TMP/plan.out" || fail "plan misses user link"
kb_line=$(grep -F -- '-c src/kb_impl.c' "$TMP/plan.out")
kt_line=$(grep -F -- '-c src/kt_impl.c' "$TMP/plan.out")
km_line=$(grep -F -- '-c src/km_impl.c' "$TMP/plan.out")
ks_line=$(grep -F -- '-c src/ks_impl.c' "$TMP/plan.out")
user_line=$(grep -F -- '-c src/user.c' "$TMP/plan.out")
user_elf_line=$(grep -F -- '-c src/user_elf.S' "$TMP/plan.out")
printf '%s\n' "$kb_line" | grep -q -- '-DKB_GROUP=1' || fail "kb group lacks its cflag"
printf '%s\n' "$kt_line" | grep -q -- '-DKT_GROUP=1' || fail "kt group lacks its cflag"
printf '%s\n' "$km_line" | grep -q -- '-DKM_GROUP=1' || fail "km group lacks its cflag"
printf '%s\n' "$ks_line" | grep -q -- '-DKS_GROUP=1' || fail "ks group lacks its cflag"
printf '%s\n' "$kb_line" | grep -q -- '-DCOMMON=1' || fail "kb group misses profile cflag"
printf '%s\n' "$kb_line" | grep -q -- '-DCPU=4' || fail "profile config variable was not expanded"
printf '%s\n' "$kb_line" | grep -q -- '-DLIBA_PKG=1' || fail "kb group misses liba build cflags"
if printf '%s\n' "$kb_line" | grep -q -- '-DLIBB_PKG=1'; then
    fail "kb group unexpectedly gets libb cflags"
fi
printf '%s\n' "$kt_line" | grep -q -- '-DLIBB_PKG=1' || fail "kt group misses libb cflags"
printf '%s\n' "$kt_line" | grep -q -- '-DLIBA_PKG=1' || fail "kt group misses transitive liba cflags"
printf '%s\n' "$km_line" | grep -q -- '-DLIBA_PKG=1' || fail "km group misses liba cflags"
printf '%s\n' "$ks_line" | grep -q -- '-DLIBB_PKG=1' || fail "ks group misses libb cflags"
printf '%s\n' "$user_line" | grep -q -- '-fPIE' || fail "user group lacks its cflag"
if printf '%s\n' "$user_line" | grep -q -- 'LIB._PKG'; then
    fail "user group unexpectedly gets package cflags"
fi
printf '%s\n' "$kb_line" | grep -q -- '-Isrc/include' || fail "kb group misses project include"
printf '%s\n' "$kb_line" | grep -q -- "-I$TMP/plan-ws/.kpm/vendor/liba/include" || \
    fail "kb group misses package include"
grep -Fxq 'ar rcs build/libkb.a build/obj/plan/kb/src/kb_impl.c.o' "$TMP/plan.out" || \
    fail "plan misses archive command"
kernel_link=$(grep -F -- '-o build/kernel.elf' "$TMP/plan.out")
user_link=$(grep -F -- '-o build/user.elf' "$TMP/plan.out")
printf '%s\n' "$kernel_link" | grep -q -- '-Wl,--start-group build/libkb.a' || \
    fail "kernel link misses ordered archive input"
printf '%s\n' "$kernel_link" | grep -q -- '-Wl,--end-group' || fail "kernel link misses group end"
printf '%s\n' "$kernel_link" | grep -q -- '-Wl,-T,kernel.ld' || fail "kernel link misses its linker script"
printf '%s\n' "$kernel_link" | grep -q -- '-Wl,-z,noexecstack' || fail "kernel link misses its ldflags"
if printf '%s\n' "$kernel_link" | grep -q -- '-static-pie'; then
    fail "kernel link unexpectedly gets user ldflags"
fi
printf '%s\n' "$user_link" | grep -q -- '-Wl,-T,user.ld' || fail "user link misses its linker script"
printf '%s\n' "$user_link" | grep -q -- '-static-pie' || fail "user link misses its ldflags"
if printf '%s\n' "$user_link" | grep -q -- '-Wl,-z,noexecstack'; then
    fail "user link unexpectedly gets kernel ldflags"
fi
grep -Fq -- 'objcopy -O binary build/kernel.elf build/kernel.bin' "$TMP/plan.out" || \
    fail "plan misses kernel objcopy"
if grep -Fq -- 'objcopy -O binary build/user.elf' "$TMP/plan.out"; then
    fail "plan unexpectedly objcopies the ELF user output"
fi
user_link_header=$(grep -n '^# kpm plan: link target user$' "$TMP/plan.out" | cut -d: -f1)
user_elf_header=$(grep -n '^# kpm plan: compile group user_elf$' "$TMP/plan.out" | cut -d: -f1)
[ -n "$user_link_header" ] && [ -n "$user_elf_header" ] && \
    [ "$user_link_header" -lt "$user_elf_header" ] || \
    fail "plan does not order user link before user_elf compile"
printf '%s\n' "$user_elf_line" | grep -q -- '-DCPU=4' || \
    fail "user_elf group misses expanded profile flags"
if [ -e "$TMP/plan-ws/build" ]; then
    fail "plan unexpectedly created build outputs"
fi
grep -Fq -- '-Wl,-T,.kpm/kpm-link-prelude.ld' "$TMP/plan.out" || \
    fail "plan misses generated link prelude"
test -f "$TMP/plan-ws/.kpm/kpm-link-prelude.ld" || \
    fail "plan did not create the link prelude"
grep -Fq 'build_cflags = ["-DLIBA_PKG=1"]' "$TMP/plan-ws/kpm.lock" || \
    fail "lock misses liba build cflags"
sed -i 's/-DKB_GROUP=1/-DKB_GROUP=2/' "$TMP/plan-ws/targets/plan.toml"
expect_fail "plan after a compile graph change" \
    sh -c "cd '$TMP/plan-ws' && '$KPM' plan"
grep -q 'changed since kpm.lock was written' "$TMP/out" || \
    fail "plan wrong error for a compile graph change"

say "graph executor builds and skips up-to-date steps"
rm -rf "$TMP/exec-ws"
mkdir -p "$TMP/exec-ws/targets" "$TMP/exec-ws/src"
cat > "$TMP/exec-ws/kpm.toml" <<'EOF'
[workspace]
name = "execws"
default_target = "exec"
targets = ["targets/exec.toml"]

[[package]]
name = "liba"
source = "path:../pkgs/liba"
EOF
cat > "$TMP/exec-ws/targets/exec.toml" <<'EOF'
[target]
name = "exec"
arch = "x86_64"
platform = "test"
boot = "none"

[toolchain]
cc = "cc"
objcopy = "objcopy"

[[compile_profile]]
name = "base"
cflags = ["-std=gnu11", "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-pic", "-fno-pie", "-nostdlib", "-mno-red-zone", "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-80387", "-nostdinc"]

[[compile_group]]
name = "main"
sources = ["src/main.c"]
profile = "base"

[[link_target]]
name = "app"
inputs = ["main"]
ldflags = ["-nostdlib", "-nostartfiles", "-nodefaultlibs", "-no-pie", "-Wl,-e,_start"]
linker_script = "link.ld"
output = "build/app"
format = "elf"

[commands]
run = ["true"]
EOF
cat > "$TMP/exec-ws/src/main.c" <<'EOF'
void _start(void)
{
    for (;;) {
    }
}
EOF
cat > "$TMP/exec-ws/link.ld" <<'EOF'
ENTRY(_start)
SECTIONS { .text : { *(.text .text.*) } }
EOF
(cd "$TMP/exec-ws" && "$KPM" sync) >/dev/null
(cd "$TMP/exec-ws" && "$KPM" build) > "$TMP/exec-build1.out"
test -s "$TMP/exec-ws/build/app" || fail "graph executor did not produce output"
(cd "$TMP/exec-ws" && "$KPM" build) > "$TMP/exec-build2.out"
grep -q "is up to date" "$TMP/exec-build2.out" || \
    fail "executor did not skip an up-to-date target"
touch "$TMP/exec-ws/src/main.c"
(cd "$TMP/exec-ws" && "$KPM" build) > "$TMP/exec-build3.out"
grep -q 'compile src/main.c' "$TMP/exec-build3.out" || \
    fail "executor did not rebuild after source change"
(cd "$TMP/exec-ws" && "$KPM" clean --target exec) > "$TMP/exec-clean.out"
test ! -e "$TMP/exec-ws/build/app" || fail "clean left link output"
test ! -e "$TMP/exec-ws/build/app.kpm-cmd" || fail "clean left link signature"
test ! -e "$TMP/exec-ws/build/obj/exec" || fail "clean left object directory"
test -f "$TMP/exec-ws/src/main.c" || fail "clean removed a source file"
grep -q 'artifact(s) removed' "$TMP/exec-clean.out" || fail "clean summary missing"
(cd "$TMP/exec-ws" && "$KPM" clean) > "$TMP/exec-clean2.out"
grep -q 'clean: 0 artifact(s) removed' "$TMP/exec-clean2.out" || \
    fail "clean was not idempotent"

say "package-owned compile sources are staged and compiled automatically"
rm -rf "$TMP/pkgs/pkgimpl" "$TMP/pkgimpl-ws"
make_repo "$TMP/pkgs/pkgimpl"
mkdir -p "$TMP/pkgs/pkgimpl/include" "$TMP/pkgs/pkgimpl/kpm"
cat > "$TMP/pkgs/pkgimpl/include/pkgimpl.h" <<'EOF'
#ifndef PKGIMPL_H
#define PKGIMPL_H
int pkgimpl_value(void);
#endif
EOF
cat > "$TMP/pkgs/pkgimpl/kpm/pkgimpl_impl.c" <<'EOF'
#include "project_config.h"
#define PKGIMPL_IMPLEMENTATION
#include "pkgimpl.h"

int pkgimpl_value(void)
{
#if !defined(PKGIMPL_EXTRA) || !defined(GROUP_FLAG) || PROJECT_PARAM != 5
#error "package source did not receive project build settings"
#endif
    return PKGIMPL_EXTRA + GROUP_FLAG + PROJECT_PARAM;
}
EOF
cat > "$TMP/pkgs/pkgimpl/kpackage.toml" <<'EOF'
[package]
name = "pkgimpl"
version = "0.1.0"
license = "MIT"
contract = "pkgimpl-1"
repository = "https://example.invalid/pkgimpl"
include = ["include"]

[build]
cflags = ["-DPKGIMPL_EXTRA=7"]
sources = ["kpm/pkgimpl_impl.c"]

[support]
arch = ["any"]
platform = ["any"]

[[artifact]]
from = "include/pkgimpl.h"
to = "include/pkgimpl.h"
EOF
git_commit "$TMP/pkgs/pkgimpl"
mkdir -p "$TMP/pkgimpl-ws/src" "$TMP/pkgimpl-ws/targets"
cat > "$TMP/pkgimpl-ws/src/project_config.h" <<'EOF'
#define PROJECT_PARAM 5
EOF
cat > "$TMP/pkgimpl-ws/src/main.c" <<'EOF'
#include "pkgimpl.h"

int main(void)
{
    return pkgimpl_value() == 13 ? 0 : 1;
}
EOF
cat > "$TMP/pkgimpl-ws/kpm.toml" <<'EOF'
[workspace]
name = "pkgimplws"
default_target = "native"
targets = ["targets/native.toml"]

[[package]]
name = "pkgimpl"
source = "path:../pkgs/pkgimpl"
EOF
cat > "$TMP/pkgimpl-ws/targets/native.toml" <<'EOF'
[target]
name = "native"
arch = "x86_64"
platform = "test"
boot = "none"

[toolchain]
cc = "cc"
ar = "ar"
objcopy = "objcopy"

[[compile_group]]
name = "main"
sources = ["src/main.c"]
deps = ["pkgimpl"]
cflags = ["-DGROUP_FLAG=1"]
include = ["src"]

[[link_target]]
name = "app"
inputs = ["main"]
output = "build/app"
format = "elf"
EOF
(cd "$TMP/pkgimpl-ws" && "$KPM" sync) >/dev/null
test -f "$TMP/pkgimpl-ws/.kpm/vendor/pkgimpl/kpm/pkgimpl_impl.c" || \
    fail "package build source was not staged"
(cd "$TMP/pkgimpl-ws" && "$KPM" plan) > "$TMP/pkgimpl-plan.out"
grep -Fq -- '-c .kpm/vendor/pkgimpl/kpm/pkgimpl_impl.c' "$TMP/pkgimpl-plan.out" || \
    fail "package build source is missing from the plan"
printf '%s\n' "$(grep -F -- '-c .kpm/vendor/pkgimpl/kpm/pkgimpl_impl.c' "$TMP/pkgimpl-plan.out")" | \
    grep -Fq -- '-DPKGIMPL_EXTRA=7' || \
    fail "package build source misses package cflags"
printf '%s\n' "$(grep -F -- '-c .kpm/vendor/pkgimpl/kpm/pkgimpl_impl.c' "$TMP/pkgimpl-plan.out")" | \
    grep -Fq -- '-DGROUP_FLAG=1' || \
    fail "package build source misses compile group cflags"
printf '%s\n' "$(grep -F -- '-c .kpm/vendor/pkgimpl/kpm/pkgimpl_impl.c' "$TMP/pkgimpl-plan.out")" | \
    grep -Fq -- '-Isrc' || \
    fail "package build source misses compile group include"
grep -q 'build_sources = \["kpm/pkgimpl_impl.c"\]' "$TMP/pkgimpl-ws/kpm.lock" || \
    fail "lock misses package build sources"
(cd "$TMP/pkgimpl-ws" && "$KPM" build) > "$TMP/pkgimpl-build.out"
grep -q 'compile .kpm/vendor/pkgimpl/kpm/pkgimpl_impl.c' "$TMP/pkgimpl-build.out" || \
    fail "build did not compile package source"
"$TMP/pkgimpl-ws/build/app" || fail "package source test program failed"
(cd "$TMP/pkgimpl-ws" && "$KPM" doctor) > "$TMP/pkgimpl-doctor.out"
grep -Fq 'ok   artifact kpm/pkgimpl_impl.c' "$TMP/pkgimpl-doctor.out" || \
    fail "doctor did not verify package build source"

say "host contracts generate ops tables; missing required symbols fail at link"
rm -rf "$TMP/pkgs/pkgops" "$TMP/pkgops-ws" "$TMP/pkgops-neg-ws"
make_repo "$TMP/pkgs/pkgops"
mkdir -p "$TMP/pkgs/pkgops/include" "$TMP/pkgs/pkgops/kpm"
cat > "$TMP/pkgs/pkgops/include/pkgops.h" <<'EOF'
#ifndef PKGOPS_H
#define PKGOPS_H
struct pkgops_ops {
    int (*value)(void);
    int (*optional)(void);
};
void pkgops_set_ops(const struct pkgops_ops *ops);
int pkgops_value(void);
#endif
EOF
cat > "$TMP/pkgs/pkgops/include/pkgops_host_ops.h" <<'EOF'
#ifndef PKGOPS_HOST_OPS_H
#define PKGOPS_HOST_OPS_H
int pkgops_host_value(void);
int pkgops_host_optional(void);
void pkgops_register(void);
#endif
EOF
cat > "$TMP/pkgs/pkgops/kpm/pkgops_impl.c" <<'EOF'
#include "pkgops.h"
static const struct pkgops_ops *g_ops;
void pkgops_set_ops(const struct pkgops_ops *ops)
{
    g_ops = ops;
}
int pkgops_value(void)
{
    return g_ops != 0 && g_ops->value != 0 ? g_ops->value() : -1;
}
EOF
cat > "$TMP/pkgs/pkgops/kpm/pkgops_defaults.c" <<'EOF'
#include "pkgops.h"
#include "pkgops_host_ops.h"
__attribute__((weak)) int pkgops_host_optional(void)
{
    return 42;
}
EOF
cat > "$TMP/pkgs/pkgops/host_contract.toml" <<'EOF'
version = 1

[host]
register = "pkgops_register"
include = ["pkgops.h", "pkgops_host_ops.h"]

[[group]]
name = "ops"
struct = "pkgops_ops"
variable = "pkgops_table"
setter = "pkgops_set_ops"

[[field]]
group = "ops"
name = "value"
symbol = "pkgops_host_value"
required = true

[[field]]
group = "ops"
name = "optional"
symbol = "pkgops_host_optional"
required = false
EOF
cat > "$TMP/pkgs/pkgops/kpackage.toml" <<'EOF'
[package]
name = "pkgops"
version = "0.1.0"
license = "MIT"
contract = "pkgops-1"
repository = "https://example.invalid/pkgops"
include = ["include"]

[build]
sources = ["kpm/pkgops_impl.c", "kpm/pkgops_defaults.c", "build/kpm/pkgops_host_ops.c"]
host_contract = "host_contract.toml"
host_contract_output = "build/kpm/pkgops_host_ops.c"

[support]
arch = ["any"]
platform = ["any"]

[[artifact]]
from = "include/pkgops.h"
to = "include/pkgops.h"

[[artifact]]
from = "include/pkgops_host_ops.h"
to = "include/pkgops_host_ops.h"
EOF
git_commit "$TMP/pkgs/pkgops"
mkdir -p "$TMP/pkgops-ws/src" "$TMP/pkgops-ws/targets"
cat > "$TMP/pkgops-ws/src/main.c" <<'EOF'
#include "pkgops.h"
#include "pkgops_host_ops.h"
int pkgops_host_value(void)
{
    return 7;
}
int main(void)
{
    pkgops_register();
    return pkgops_value() == 7 ? 0 : 1;
}
EOF
cat > "$TMP/pkgops-ws/kpm.toml" <<'EOF'
[workspace]
name = "pkgopsws"
default_target = "native"
targets = ["targets/native.toml"]

[[package]]
name = "pkgops"
source = "path:../pkgs/pkgops"
EOF
cat > "$TMP/pkgops-ws/targets/native.toml" <<'EOF'
[target]
name = "native"
arch = "x86_64"
platform = "test"
boot = "none"

[toolchain]
cc = "cc"
ar = "ar"
objcopy = "objcopy"

[[compile_group]]
name = "main"
sources = ["src/main.c"]
deps = ["pkgops"]

[[link_target]]
name = "app"
inputs = ["main"]
output = "build/app"
format = "elf"
EOF
(cd "$TMP/pkgops-ws" && "$KPM" sync) >/dev/null
test -f "$TMP/pkgops-ws/.kpm/vendor/pkgops/build/kpm/pkgops_host_ops.c" || \
    fail "kpm did not generate host ops table"
grep -q '\.value = pkgops_host_value,' "$TMP/pkgops-ws/.kpm/vendor/pkgops/build/kpm/pkgops_host_ops.c" || \
    fail "generated host ops table misses required field"
grep -q '\.optional = pkgops_host_optional,' "$TMP/pkgops-ws/.kpm/vendor/pkgops/build/kpm/pkgops_host_ops.c" || \
    fail "generated host ops table misses optional field"
grep -q 'pkgops_set_ops(&pkgops_table);' "$TMP/pkgops-ws/.kpm/vendor/pkgops/build/kpm/pkgops_host_ops.c" || \
    fail "generated host registration does not call the setter"
(cd "$TMP/pkgops-ws" && "$KPM" plan) > "$TMP/pkgops-plan.out"
grep -Fq -- '-c .kpm/vendor/pkgops/build/kpm/pkgops_host_ops.c' "$TMP/pkgops-plan.out" || \
    fail "generated host ops table is missing from the plan"
(cd "$TMP/pkgops-ws" && "$KPM" build) > "$TMP/pkgops-build.out"
grep -q 'compile .kpm/vendor/pkgops/build/kpm/pkgops_host_ops.c' "$TMP/pkgops-build.out" || \
    fail "build did not compile the generated host ops table"
"$TMP/pkgops-ws/build/app" || fail "generated host ops table program failed"

mkdir -p "$TMP/pkgops-neg-ws/src" "$TMP/pkgops-neg-ws/targets"
cp "$TMP/pkgops-ws/kpm.toml" "$TMP/pkgops-neg-ws/kpm.toml"
cp "$TMP/pkgops-ws/targets/native.toml" "$TMP/pkgops-neg-ws/targets/native.toml"
cat > "$TMP/pkgops-neg-ws/src/main.c" <<'EOF'
#include "pkgops.h"
#include "pkgops_host_ops.h"
int main(void)
{
    pkgops_register();
    return pkgops_value() == 7 ? 0 : 1;
}
EOF
(cd "$TMP/pkgops-neg-ws" && "$KPM" sync) >/dev/null
expect_fail "missing required host symbol" \
    sh -c "cd '$TMP/pkgops-neg-ws' && '$KPM' build"
grep -q "undefined reference to .*pkgops_host_value" "$TMP/out" || \
    fail "missing required host symbol did not fail at link time"

say "a package has exactly one build table"
rm -rf "$TMP/pkgs/badbuild" "$TMP/badbuild-ws"
make_repo "$TMP/pkgs/badbuild"
mkdir -p "$TMP/pkgs/badbuild/include"
printf '#define BADBUILD 1\n' > "$TMP/pkgs/badbuild/include/bad.h"
cat > "$TMP/pkgs/badbuild/kpackage.toml" <<'EOF'
[package]
name = "badbuild"
version = "0.1.0"
license = "MIT"
contract = "badbuild-1"
repository = "https://example.invalid/badbuild"
include = ["include"]

[[build]]
cflags = ["-DBADBUILD=1"]

[support]
arch = ["any"]
platform = ["any"]

[[artifact]]
from = "include/bad.h"
to = "include/bad.h"
EOF
git_commit "$TMP/pkgs/badbuild"
write_targets "$TMP/badbuild-ws"
cat > "$TMP/badbuild-ws/kpm.toml" <<'EOF'
[workspace]
name = "badbuildws"
default_target = "native"
targets = ["targets/native.toml"]

[[package]]
name = "badbuild"
source = "path:../pkgs/badbuild"
EOF
expect_fail "package with [[build]]" sh -c "cd '$TMP/badbuild-ws' && '$KPM' sync"
grep -q 'build' "$TMP/out" || fail "package [[build]] wrong error"
test ! -e "$TMP/badbuild-ws/kpm.lock" || fail "bad package unexpectedly produced a lock"

say "build and run selected target"
(cd "$TMP/ws" && "$KPM" build --target native)
test -s "$TMP/ws/build/app.native" || fail "native build output missing"
(cd "$TMP/ws" && "$KPM" run --target native)
test -f "$TMP/ws/ran.native.native" || fail "run marker missing"

say "test-matrix exercises every target"
(cd "$TMP/ws" && "$KPM" test-matrix)
test -s "$TMP/ws/build/app.alt" || fail "alt build output missing"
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
    grep -Fxq 'setup' "$TMP/comp-commands.out" || fail "completion misses setup"
    grep -Fxq 'clean' "$TMP/comp-commands.out" || fail "completion misses clean"
    grep -Fxq 'plan' "$TMP/comp-commands.out" || fail "completion misses plan"
    comp_out 2 kpm sync -- > "$TMP/comp-sync.out"
    grep -Fxq -- '--update' "$TMP/comp-sync.out" || fail "completion misses --update"
    grep -Fxq -- '--allow-dirty' "$TMP/comp-sync.out" || fail "completion misses --allow-dirty"
    comp_out 2 kpm add -- > "$TMP/comp-add.out"
    grep -Fxq -- '--version' "$TMP/comp-add.out" || fail "completion misses add --version"
    grep -Fxq -- '--source' "$TMP/comp-add.out" || fail "completion misses add --source"
    grep -Fxq -- '--no-deps' "$TMP/comp-add.out" || fail "completion misses add --no-deps"
    comp_out 2 kpm list -- > "$TMP/comp-list.out"
    grep -Fxq -- '--all' "$TMP/comp-list.out" || fail "completion misses list --all"
    comp_out 2 kpm explain -- > "$TMP/comp-explain.out"
    grep -Fxq -- '--all' "$TMP/comp-explain.out" || fail "completion misses explain --all"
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
