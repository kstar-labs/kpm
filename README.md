# kpm

`kpm` 是一个面向 k* 内核库生态的**工作区、包管理器和轻量构建驱动**。它不尝试成为通用 C 包管理器，也不试图替代完整的 CMake/Make 构建系统。新的 build graph、`kpm plan`、内置增量执行器已经实现；权威设计见 [docs/build-model.md](docs/build-model.md)。它解决的是内核库生态里最难、最容易出错的那几件事：

- 每个包有一个 manifest，描述版本、来源、生成方式、产物、架构/平台支持、许可证和对外契约版本；
- workspace 描述包集合，以及一个或多个 target（架构、平台、启动协议、配置和验证命令）；
- `kpm.lock` 固定源码 commit、版本、生成器版本、产物哈希、target 构建图哈希和 package build requirements；
- `kpm sync` 按 lockfile 执行生成、校验哈希，并把产物放进隐藏的 `.kpm/vendor` 缓存目录；
- `kpm plan` 根据新 build graph 打印每个源文件的编译命令和每个 link target 的链接命令，但不执行；
- `kpm build` 使用新 build graph 的内置执行器（目标文件隔离、签名判断和 `-MMD` 依赖跟踪）；target 必须具备 build graph；
- `kpm run` 执行 target 的 run argv；
- `kpm test-matrix` 执行 target 的 run argv，不再强制需要 `run.sh`；
- `kpm list` / `kpm explain` 从 workspace 配置的只读多版本 registry 查询包目录；
- `kpm init` / `kpm add` 创建工作区，并按 registry 元数据选择包版本、添加包源和依赖；
- `kpm setup` 是面向初学者的首次配置向导：默认主机架构 musl 工具链、QEMU 和 shell PATH；
- `kpm clean` 删除 build graph 生成的对象、link 输出和签名文件。

当前版本 **0.1.0**，对应第一阶段 MVP。它已经可以用一个 workspace 管理多个 Git 仓库中的包，并重复生成、校验和分发它们的产物。

## 初次配置

第一次拿到 `kpm` 后，先执行：

```sh
kpm setup
```

`setup` 的目标是尽快得到一个可以 build/run 的环境。默认值：

- cache 目录：`$XDG_CACHE_HOME/kpm` 或 `~/.cache/kpm`（`--cache` / `KPM_CACHE_DIR` 可覆盖）；
- musl 工具链：只安装**当前主机架构**（`x86_64` / `aarch64` / `riscv64`）；
- QEMU：只检查所选工具链对应的 `qemu-system-*`，缺失时询问是否通过 `apt-get` 安装；
- shell 环境：写入 `~/.config/kpm/env.sh`，并把 source 行加入 `$SHELL` 对应的启动文件（bash 为 `~/.bashrc`，zsh 为 `~/.zshrc`，其他为 `~/.profile`）。

交互模式只询问必要项：

1. 要安装哪些工具链（默认主机架构；可输入 `all`、`none` 或逗号分隔列表）；
2. 是否把 kpm/工具链路径加入 shell 启动文件；
3. 如果 QEMU 缺失，是否用 `apt-get` 安装。

cache、本地 tarball 目录和 shell 启动文件不再逐项提问；需要自定义时使用对应选项或环境变量。`--yes` 接受默认组合：主机架构工具链、缺失时用 apt 安装 QEMU、写入 shell PATH。

`setup` 还会检查 `git`、`curl`、`tar`、`gzip`、`cc`、`ar`、`objcopy`、`make`、`python3`，缺失时打印 Debian/Ubuntu 安装命令；这些 host 工具不会由 `setup` 自动安装。`--toolchain-source DIR` 或 `KPM_TOOLCHAIN_SOURCE` 可改用本地 `<triplet>-linux-musl-cross.tgz`，不再交互询问。

它写出：

- `~/.config/kpm/config.toml`（或 `$XDG_CONFIG_HOME/kpm/config.toml`）；
- `~/.config/kpm/env.sh`，导出 `KPM_CACHE_DIR`、`KPM_TOOLCHAIN_DIR` 并把 kpm 和工具链的 `bin` 加入 PATH；
- 在 shell startup file 中追加 `. '.../env.sh'`。

工具链安装到 `<cache>/toolchains/<triplet>-linux-musl-cross`，下载缓存位于
`<cache>/downloads`。环境文件写入后，当前 shell 还需要执行：

```sh
. ~/.config/kpm/env.sh
```

或者新开一个 shell。首次在交互终端里直接运行 `kpm` 且还没有 setup 配置时，也会自动进入该向导。
非交互环境可以使用：

```sh
kpm setup --cache DIR --toolchains all \
  --toolchain-source /path/to/tarballs --qemu skip --no-write-env
```

QEMU 通过 Debian/Ubuntu 的 `apt-get` 安装（没有额外的独立二进制下载后端）；工具链下载需要 `curl` 和解包工具。
当前 cache 保存下载的 tarballs 和工具链；workspace 的 `.kpm/vendor` 与 `.kpm/sources` 仍按 workspace 本地管理。

## 创建工作区

```sh
kpm init my-kernel
cd my-kernel
kpm add kb
kpm sync
```

`init` 创建一个 **kb hello 模板**：

- `kpm.toml`（默认 target 和 registry）
- `targets/x86_64-qemu-q35-multiboot1.toml`（包含 `[toolchain]`、compile profile/group、link target 和直接 QEMU run argv）
- `src/main.c`
- `linker/x86_64-qemu-q35-multiboot1.ld`（最小身份映射 linker script）
- `.gitignore`

没有 Makefile，也没有 run.sh。hello 源码使用 `kb`；`init` 不自动添加包，下一步仍
需要 `kpm add kb`。`add` 把包源写进 `kpm.toml`，`sync` 才克隆 source、生成
artifact 和写入 lock，之后可以直接 `kpm build` / `kpm run`。hello 模板使用新的 build graph 和内置执行器，不再需要 Makefile 或 run.sh。

## 最短使用路径

```sh
kpm setup                # 首次使用：主机架构工具链、QEMU、shell PATH
cd /path/to/workspace
kpm sync                 # 首次生成 kpm.lock 和 .kpm/vendor，之后校验
kpm doctor               # 检查 lock、target 配置和 vendor
kpm plan                 # 若 target 使用新 build graph，打印计划，不执行
kpm build                # 用内置执行器构建默认 target
kpm clean                # 删除所有 target 的 build 输出
kpm test-matrix          # 遍历所有 target，依次 build + run
```

`.kpm/vendor` 是本地生成目录，通常加入 `.gitignore`；新 clone 只需要保留
manifest 和提交的 `kpm.lock`，然后运行 `kpm sync`。用户不需要手工创建这个目录。

升级一个 Git source 或修改 target 配置后：

```sh
kpm sync --update
```

如果只是本地修改后要继续验证，可以先用 `kpm sync --update --allow-dirty`，但要把 lock 中的 `source_dirty` 警告当作临时状态。

## 明确不做的事

第一阶段**不**实现：

- 带发布、认证和预生成产物的远程 registry 服务；当前实现只读静态多版本 index（见 [docs/registry.md](docs/registry.md)）；
- 同时安装同一包的多个版本（一个 workspace 中同一个包仍只解析一个 active 版本）；`kpm add` 支持版本选择和基础依赖版本匹配，但不是完整求解器；
- `sync` 自动解析/拉取未在 workspace 中列出的依赖；`kpm add` 会按 registry 把依赖写入 workspace，但 `sync` 本身不自动补包；
- 完整 CMake/Make 级通用 C/C++ 构建系统；当前有显式 build graph、plan 和串行增量执行器；
- 二进制包发布；
- 面向所有架构/平台的链接脚本、启动协议和 QEMU 参数自动生成；`init` 只提供最小 x86_64 hello 模板。

这些功能只有在前述语义稳定、并且确实出现多个消费者之后再考虑。

---

## 构建

构建 `kpm` 自身要求 C11 编译器、GNU make、`git`；`kpm list` / `kpm explain` 还需要 `curl`。项目编译需要一个 C 编译器、`ar` 和 `objcopy`：新 build graph 通过 `[toolchain].cc` / `.ar` / `.objcopy` 指定。`kpm plan` 只打印命令，不调用编译器；`kpm build` 使用内置增量执行器。当前不引入外部 `ninja`；Ninja 源码 vendoring 保留为后续可选后端，见 ADR。

```sh
make                 # 生成 build/kpm
make test            # 构建并运行集成测试
make install         # 默认安装 kpm 和 bash 补全到 /usr/local
make install PREFIX=$HOME/.local
make deb             # 生成可直接分享安装的 .deb 到 build/
make clean
```

`make install` 安装两个文件：

- `$(PREFIX)/bin/kpm`
- `$(PREFIX)/share/bash-completion/completions/kpm`

`make deb` 使用 `dpkg-deb` 在 `build/` 下生成可直接分享的包，例如：

```sh
make deb
# build/kpm_0.1.0_amd64.deb

sudo apt install ./build/kpm_0.1.0_amd64.deb
```

该包安装到 `/usr/bin/kpm` 和
`/usr/share/bash-completion/completions/kpm`。朋友安装时由 `apt` 解析
`git`、`curl`、`ca-certificates` 等依赖，不需要自己编译 `kpm`。

所有 C 文件使用 `-std=c11 -Wall -Wextra -Wpedantic -Werror` 编译；不依赖 libc 之外的第三方库。`sync` / `build` / `run` 不访问网络；`list` / `explain` 通过外部 `curl` 读取 registry。

## Bash 补全

这里的 Tab 补全由交互式 shell 完成，不是 `kpm` 自己读取键盘。当前系统使用
Bash，流程是：

1. Bash 的 Readline 读取终端输入，把 Tab 交给可编程补全；
2. bash-completion 的 completion loader 根据命令名 `kpm` 在
   `~/.local/share/bash-completion/completions/` 或系统目录寻找补全文件；
3. `completion/kpm.bash` 用 `complete -F _kpm_completion kpm` 注册补全函数；
4. 按 Tab 时 Bash 调用 `_kpm_completion`，它读取 `COMP_WORDS` / `COMP_CWORD`，
   把候选写入 `COMPREPLY`，Readline 负责列出或插入候选；
5. 命令名和选项候选在补全脚本内；`build`/`run` 的 `--target` 值通过
   `kpm __targets` 动态读取当前 workspace（包括前面 `-C` 指定的 workspace）。

安装后，`~/.bashrc` 已经加载 bash-completion 的环境会按需自动读取该文件；
当前已打开的 shell 可以立即执行：

```sh
source "$HOME/.local/share/bash-completion/completions/kpm"
```

可补全的例子：

- `kpm <TAB>`：`init`、`add`、`sync`、`build`、`run`、`test-matrix`、`tree`、`doctor`、`list`、`explain` 等命令；
- `kpm sync --<TAB>`：`--update`、`--allow-dirty`；
- `kpm build --target <TAB>` / `kpm run --target <TAB>`：workspace 中的 target 名；
- `kpm build --target=<TAB>`：同样列出 target，并保留 `--target=` 前缀；
- `kpm -C <TAB>`：目录补全。

如果 `kpm` 不在 `PATH` 中，target 名补全无法调用辅助命令；设置
`KPM_COMPLETION_BIN=/path/to/kpm` 即可。当前只提供 Bash 补全。

## 工作区布局

一个 workspace 通常是一个内核工程根目录：

```text
workspace/
├── kpm.toml
├── kpm.lock                  # 提交；固定源码、版本和产物哈希
├── .kpm/                     # 缓存和生成物，应加入 .gitignore
│   ├── vendor/               # kpm sync 生成的库产物
│   └── sources/              # git source 缓存（如有）
├── targets/
│   ├── x86_64-qemu-q35.toml
│   └── aarch64-qemu-virt.toml
└── ...
```

workdir 中的 `kpm.toml` 可以位于任意父目录，命令会自动向上查找。也可以用 `kpm -C DIR ...` 指定起点。

---

## 包 manifest：`kpackage.toml`

每个包仓库的根目录放一个 `kpackage.toml`。以 `kt` 为例：

```toml
[package]
name = "kt"
version = "0.1.0"
license = "MIT"
contract = "kt-host-1"
repository = "https://github.com/kstar-labs/kt"
include = ["include"]

[generate]
argv = ["make", "single-header"]
version = "0.1.0"

[support]
arch = ["any"]
platform = ["any"]
boot = ["any"]

[[artifact]]
from = "build/single-header/kt.h"
to = "include/kt.h"
```

对应的 `km` 和 `ks` 只需改 `name/version/contract/artifact`：

```toml
# km
version = "0.3.0"
contract = "km-host-1"
repository = "https://github.com/kstar-labs/km"

[generate]
argv = ["make", "single-header"]
version = "0.3.0"

[[artifact]]
from = "build/single-header/km.h"
to = "include/km.h"
```

```toml
# ks
version = "0.3.0"
contract = "ks-host-1"
repository = "https://github.com/kstar-labs/ks"

[generate]
argv = ["make", "single-header"]
version = "0.3.0"

[[artifact]]
from = "dist/ks.h"
to = "include/ks.h"
```

### 字段说明

`[package]`

- `name`：包名，唯一，用于 vendor 子目录和依赖引用；
- `version`：必须是 `MAJOR.MINOR.PATCH`；
- `license`：许可证名称，如 `MIT`；
- `contract`：对外接口契约版本，例如 `kt-host-1`。它和包版本分开，host-op 增删时应当修改契约号；
- `repository`：源仓库地址，用于记录和审计；
- `include`：stage 后需要暴露的包含目录列表，必须是安全相对路径，不能为空。

`[build]`（可选，单表；这是 package build requirements，不是已删除的 target `[build]` builder）

- 一个包最多只能有一个 `[build]` 表；`[[build]]`、build variants 和按 target 选择包编译方式都会被拒绝；
- `cflags`：包的公开编译要求；只对依赖闭包包含该包的 compile group 生效；
- `sources`：package-owned compile source，路径相对包源码根目录，文件后缀必须是
  `.c`、`.S` 或 `.s`，例如 `["kpm/kb_impl.c"]`。`kpm sync` 会把这些文件 stage 到
  `.kpm/vendor/<package>/<path>`，并在 lock 中记录它们；
- 依赖闭包包含该包的 compile group 会自动追加这些源文件，并使用该 group 的
  profile、cflags 和 include 编译。用户不需要在 workspace 中再写
  `*_impl.c`；如果手写同名实现文件，会出现重复定义；
- package-owned source 是包的构建行为，不按 target 选择不同源文件；不同实现方式需要
  不同 package 或版本；
- 如果同一个 link target 内有多个 compile group 都依赖同一 package，该 package 的实现
  源文件会在这些 group 中分别编译；同一 link target 只需要一个包含该实现的 group；
- `host_contract` / `host_contract_output`：可选，用一份机器可读的 host contract
  生成固定符号名的 host ops 赋值表和注册函数。`host_contract_output` 必须同时列在
  `[build].sources` 中；`kpm sync` 会生成该文件并作为普通 package source 锁定、stage 和
  编译；
- 当前仍不包含 package link requirements。

一个最小 host contract 示例：

```toml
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
```

kpm 生成：

```c
static const struct pkgops_ops pkgops_table = {
    .value = pkgops_host_value,
};

void pkgops_register(void)
{
    pkgops_set_ops(&pkgops_table);
}
```

`required` 是契约元数据；真正的“缺失即失败”由链接期符号绑定实现：required
符号由生成表强引用，库不提供默认实现；optional 符号由库提供 weak 默认实现，宿主
可以定义同名 strong 符号覆盖。kpm 不解析 C 结构体；字段、符号和 required/optional
分类由 contract 显式声明。

`[generate]`（可选）

- `argv`：生成命令 argv，从包源码根目录执行，**不使用 shell 解析**；
- `version`：生成器版本，必须显式声明。生成器的源码本身同时由 lockfile 的源码 commit 固定。

`[support]`

- `arch`、`platform`：包支持的架构和平台，必填，可包含 `"any"`；
- `boot`：可选，支持列表，缺省表示不限制；
- 当前规则是**每个 workspace package 都必须支持 workspace 中的所有 target**。

`[[artifact]]`

- `from`：相对包源码根目录的生成物路径；
- `to`：相对该包 vendor 目录的目标路径；
- 第一阶段只支持单个普通文件，不支持目录复制。一个包可以声明多个 artifact。
- 声明了生成器的包，生成器预期会产出其全部 artifact。

`[[dependency]]`（可选）

```toml
[[dependency]]
name = "kt"
version = "^0.1"
```

当前支持的版本约束：

- `*`；
- 精确版本，如 `0.1.0`；
- caret，如 `^0.1.0`、`^0.1`；
- tilde，如 `~0.1.0`。

`sync` 阶段要求所有依赖都显式列在 workspace 的 `[[package]]` 中；`kpm add`
会根据 registry 元数据把依赖写入 workspace，但 `sync` 本身不做传递依赖解析。
依赖信息用于版本约束校验和 `kpm tree`。

---

## 工作区 manifest：`kpm.toml`

```toml
[workspace]
name = "kt-demo"
default_target = "x86_64-qemu-q35-multiboot1"
targets = [
  "targets/x86_64-qemu-q35-multiboot1.toml",
]
registry = "https://example.invalid/kpm"

[[package]]
name = "kt"
source = "path:../../kt"

[[package]]
name = "km"
source = "path:../../km"

[[package]]
name = "ks"
source = "path:../../ks"
```

`source` 支持两种形式：

- `path:relative/or/absolute/path`：本地 checkout。该目录必须是 Git 工作树，`kpm` 会记录其 `HEAD`。
- `git:https://host/repo.git` 或 `git:https://host/repo.git#ref`：Git 仓库。workspace 会在 `.kpm/sources/<name>` 中缓存一份，并按 lockfile 的 commit 检出。`#ref` 只在首次同步和 `--update` 时用于选择初始版本。

`registry` 是可选的包目录索引 base URL，缺省为
`https://cxc.net.cn/kpm`；`kpm list` / `kpm explain` / `kpm add` 读取
`<registry>/index.toml`。环境变量 `KPM_REGISTRY` 会覆盖该字段。`registry`
不写入 `kpm.lock`，只影响查询和添加命令；索引格式与部署见
[docs/registry.md](docs/registry.md)。`kpm init` 会显式写入默认地址。

`vendor` 缺省为 `.kpm/vendor`。这个目录由 `kpm` 整体管理，**同步时会整体替换**；它通常是 gitignore 的本地缓存，`kpm sync` 会自动创建，用户不需要手工创建。也可以显式设置 `vendor` 把产物放到项目内其他目录。生成物布局是：

```text
.kpm/vendor/<package>/<artifact.to>
```

比如：

```text
.kpm/vendor/kt/include/kt.h
.kpm/vendor/km/include/km.h
.kpm/vendor/ks/include/ks.h
```

### 本地 source 的脏状态

默认行为是严格保证可复现：

- 首次创建 lock 或 `--update` 时，如果本地 source 有未提交修改，`sync` 失败；
- 如果 lock 是基于干净源码创建的，后续 `sync` 发现工作树变脏也会失败；
- 确实要在开发中锁定一个脏源码树，可以使用 `kpm sync --update --allow-dirty`。lockfile 会记录 `source_dirty = true`，`kpm doctor` 会持续告警。这样的 lock 不能脱离当前工作树重建，不应作为发布锁。

生成器输出如果需要写入包仓库，应该被包仓库的 `.gitignore` 忽略，否则会被本地脏检查发现。

---

## Target 描述

`targets/*.toml` 描述一个平台 target，并可以包含两套构建入口：

- 新的 build graph：`[[compile_profile]]` / `[[compile_group]]` / `[[archive]]` / `[[link_target]]`，由 `kpm plan` 和 `kpm build` 使用。
- target `[build]` 和 `[compile]` 段已经删除；`[commands]` 现在只接受 `run`，不接受 `build`。

新模型的权威字段、标志优先级、lock 语义和迁移步骤见
[docs/build-model.md](docs/build-model.md)。

### 新 build graph

```toml
[target]
name = "x86_64-qemu-q35-multiboot1"
arch = "x86_64"
platform = "qemu-q35"
boot = "multiboot1"

[toolchain]
cc = "gcc"
ar = "ar"
objcopy = "objcopy"

[[compile_profile]]
name = "kernel"
cflags = ["-mcmodel=small", "-DCPU=$(SMP)"]
include = ["kernel/include"]

[[compile_group]]
name = "kernel"
sources = ["kernel/main.c"]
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
ldflags = ["-nostdlib"]
linker_script = "kernel/arch/x86_64/link.ld"
output = "build/kernel.bin"
format = "binary"
```

- 新 build graph 是**自包含**的：编译 flags 全部来自 compile profiles/groups 和 package build requirements，不存在 target 全局 `[compile]` 配置。
- `[toolchain]` 可选；`cc` 缺省 `cc`，`ar` 缺省 `ar`，`objcopy` 缺省 `objcopy`。工具链路径不进入 lock。
- `[[compile_profile]]` 是可复用的 cflags/include 集合，不包含 package 依赖。
- `[[compile_group]]` 是编译单元：`sources` 支持文件和目录（递归扫描 `.c`/`.S`/`.s`）；`deps` 是 package 依赖；`profile` 可选；`needs` 是对 link target 的依赖；`cflags`、`include` 是该组额外设置。
- `[[archive]]` 用 `ar rcs` 把若干 compile group 合成静态库；`[[link_target]]` 的 `inputs` 是**有序链接项**，普通名字可以引用 compile group 或 archive，以 `-` 开头的项原样作为 linker 参数，因此可写 `-Wl,--whole-archive`。
- compile profile/group 的 package 依赖闭包决定它拿到的 package include、package `build.cflags` 和 package-owned compile source；不会拿到无关 package 的 flags 或源文件。package source 会和项目源文件一起编译到该 group 中。
- 编译参数顺序：profile cflags → package build cflags（依赖闭包）→ group cflags → group include → profile include → package include。链接参数顺序：link prelude → link target ldflags → linker script → 输出和有序 link items。
- flags 中可以用 `$(NAME)` 或 `${NAME}` 引用 target `[config]` 的值；`kpm plan` 在生成计划时展开，不经过 shell。
- 目标文件路径按 target 隔离：`build/obj/<target>/<group>/<source>.o`。
- `kpm plan` 按依赖排序输出：compile group 的 `needs`、archive 输入和 link target 输入都会形成先后关系。
- target 配置哈希包含 compile profiles、compile groups、archives 和 link targets；修改 task graph 后需要 `kpm sync --update`。
- 新 build graph 支持 `kpm plan` 和串行增量执行器；package-owned compile source 已实现，package link requirements 尚未实现。

### 运行命令

target 的 `[commands]` 现在只接受 `run`：

```toml
[commands]
run = ["qemu-system-x86_64", "-machine", "q35", "-kernel", "build/kernel.bin"]
```

- `[commands].run` 是 `kpm run` / `kpm test-matrix` 使用的 argv。
- target 不再接受 `[commands].build`；构建入口只有 build graph。
- target `[compile]` 的全局 cflags/ldflags、target `[build]` 原型和 KPM_CFLAGS/KPM_LDFLAGS 环境变量都已删除。

### 命令环境变量

构建和运行命令会额外得到：

| 变量 | 值 |
|---|---|
| `KPM_TARGET` | target 名字 |
| `KPM_TARGET_ARCH` | 架构 |
| `KPM_TARGET_PLATFORM` | 平台 |
| `KPM_TARGET_BOOT` | 启动协议 |
| `KPM_TARGET_FILE` | target 描述文件的绝对路径 |
| `KPM_CONFIG_HASH` | target 配置哈希 |
| `KPM_WORKSPACE` | workspace 根目录 |
| `KPM_LOCK` | lockfile 路径 |
| `KPM_VENDOR` | vendor 根目录（默认 `.kpm/vendor`） |
| `KPM_INCLUDE_DIRS` | 所有已锁定包的 include 目录，冒号分隔 |

这些环境变量用于 target 的 `[commands].run` 外部运行命令。`kt-demo` 的直接 `make` 路径使用 Makefile 自己的回退 flags；`kpm build` 使用新 build graph，不依赖这些环境变量，也不经过 shell。

---

## Lockfile：`kpm.lock`

`kpm sync` 生成并维护 `kpm.lock`。一个典型文件包含：

```toml
lock_version = 1
kpm_version = "0.1.0"
hash_algorithm = "sha256"
workspace = "kt-demo"
default_target = "x86_64-qemu-q35-multiboot1"
vendor = ".kpm/vendor"

[[target]]
name = "x86_64-qemu-q35-multiboot1"
arch = "x86_64"
platform = "qemu-q35"
boot = "multiboot1"
config_hash = "…64 hex…"

[[package]]
name = "kt"
version = "0.1.0"
license = "MIT"
contract = "kt-host-1"
repository = "https://github.com/kstar-labs/kt"
source = "path:../../kt"
source_commit = "96895b74…"
source_dirty = false
generator = ["make", "single-header"]
generator_version = "0.1.0"
include = ["include"]
build_cflags = ["-mno-red-zone"]
build_sources = ["kpm/kt_impl.c"]
manifest_hash = "…64 hex…"

[[artifact]]
package = "kt"
path = "include/kt.h"
sha256 = "…64 hex…"
size = 208952

[[dependency]]
package = "some-adapter"
name = "kt"
constraint = "^0.1"
resolved = "0.1.0"
```

锁定内容：

- package 版本、许可证、契约版本、repository；
- workspace source 与 `source_commit`（本地路径记录当前 Git HEAD，Git source 记录检出的 commit）；
- `source_dirty`（是否允许了脏源码锁定）；
- 生成器 argv 和 `generator_version`；
- include 目录、package build cflags 和 package build sources；
- 每个 artifact（包括 package build source）的 SHA-256 和大小；
- 每个 target 的配置哈希（包含 compile profiles、groups、archives、link targets）；
- 依赖约束和解析到的版本。

target 配置哈希固定 build graph，但不记录生成的编译/链接命令行；`kpm plan` 是 target 文件、
lock package 集合和 lock package build requirements 的确定性函数。工具链路径属于环境配置，不写入 lock。

`manifest_hash` 是 `kpackage.toml` 文件本身的 SHA-256，用于快速判断 manifest 是否被修改。它不是替代语义校验，但可以在 `sync` 时尽早发现不一致。

---

## 命令

### `kpm setup [options]`

交互式或非交互式完成首次环境配置。默认安装**当前主机架构**的 musl 工具链，交互模式只询问工具链列表、是否写入 shell PATH，以及缺失 QEMU 时是否用 `apt-get` 安装；cache、本地 tarball 目录和 shell startup file 使用默认值或选项指定的值。

选项：

- `--cache DIR`：缓存目录，默认 `~/.cache/kpm`；
- `--toolchains LIST`：`host`（默认）、`all`、`none` 或逗号分隔的 `x86_64,aarch64,riscv64`；
- `--toolchain-source DIR`：使用本地的 `<triplet>-linux-musl-cross.tgz`（也可用 `KPM_TOOLCHAIN_SOURCE` 环境变量）；
- `--qemu apt|skip`：缺失 QEMU 时通过 `apt-get` 安装或跳过；
- `--write-env` / `--no-write-env`：写入或跳过 `env.sh` 和 shell startup file；
- `--shell-rc FILE`：覆盖自动检测的 shell startup file；
- `--yes`：不交互，使用主机架构工具链、缺失时安装 QEMU、写入 shell PATH。

安装完成后会报告缺失的 host 工具；这些工具需要用户自行安装。没有 `~/.config/kpm/config.toml` 时，在交互终端直接运行 `kpm` 也会自动进入 setup。配置文件可通过 `KPM_CONFIG_DIR` 覆盖，cache 可通过 `KPM_CACHE_DIR` 覆盖。

### `kpm init [DIR]`

创建一个 kb hello workspace（默认当前目录；给定 DIR 时创建该目录）。它生成：

- `kpm.toml`，其中包含默认 target 和 registry；
- `targets/x86_64-qemu-q35-multiboot1.toml`，使用新的
  `[[compile_profile]]` / `[[compile_group]]` / `[[link_target]]` graph 和直接 QEMU `run` argv；
- `src/main.c`
- `linker/x86_64-qemu-q35-multiboot1.ld`，最小身份映射 linker script；
- 如果不存在 `.gitignore`，写入 `/.kpm/`、`/build/`。

初始化后 package 列表为空，hello 源码需要 `kb`：执行 `kpm add kb`，然后
`kpm sync --update`、`kpm build`、`kpm run`。`kb` 的 package-owned 实现源由 `kpm sync`
自动 stage 并编译，因此模板不再生成 `src/kb_impl.c`。`init` 不会覆盖已有的
`kpm.toml`、生成源码或 linker script。

### `kpm add NAME[@VERSION] [--version CONSTRAINT] [--source SPEC] [--no-deps]`

在已有 workspace 中登记或更新一个包：

- 默认选择 registry 中该包的最高版本；
- `NAME@VERSION` 选择精确版本，`--version CONSTRAINT` 按 semver 约束选择最高匹配
  版本；
- 选中版本后，把 `repository` 和可选 `ref` 转成 `git:` source（有 `ref` 时写成
  `git:<repo>#<ref>`）写入 `kpm.toml`，并递归添加 registry 声明的依赖；依赖也选择
  满足约束的最高版本；
- `NAME@VERSION` 或 `--version` 可以更新 workspace 中已有的同名包；不带版本选择器的
  `kpm add NAME` 遇到已存在的包仍会报错；
- 已经在 workspace 中的依赖不会因 `add` 自动切换版本；`sync` 会校验它们的版本约束；
- `--no-deps` 只添加请求的包；
- `--source path:...|git:...` 为请求的包指定 source；此模式只添加该包，不查询
  依赖，也不能和版本选择器组合。

`add` 只修改 `kpm.toml`，不复制 vendor、不生成 lock；之后需要
`kpm sync`（已有 lock 时用 `kpm sync --update`）。`sync` 本身不做版本选择，始终按
`kpm.toml` 中的精确 source 锁定。

### `kpm sync [--update] [--allow-dirty]`

没有 `kpm.lock` 时，解析当前 source，执行生成器，写入 lockfile 和 vendor。

lock 已存在时，不更新：

1. 校验 workspace、target、package 集合与 lock 一致；
2. Git source 检出 lock 中的 commit；本地 source 检查当前 HEAD 是否匹配；
3. 检查 package manifest 的 `manifest_hash` 和元数据；
4. 在**不更新 lock、不更新 Git commit** 的前提下重新执行生成器；
5. 校验生成结果与 lock 中每个 artifact 的哈希和大小；
6. 重新安装 vendor 目录。

因此 `sync` 也是“锁文件仍然正确”的验证动作。如果生成器、源码或 target 配置改变了，应使用：

```sh
kpm sync --update
```

`--update` 会重新解析当前源码 HEAD、重新生成并改写 lockfile；对于 `git:` source，会重新克隆 source cache 以取得当前默认分支或 `#ref` 的最新内容。对于本地路径 source，则使用当前 Git HEAD。

`--allow-dirty` 只在创建或更新 lock 时生效，用于记录本地脏源码；不会让一个已有 clean lock 自动接受源码改动。

### `kpm plan [--target NAME]`

加载并校验 lock、target 配置和 vendor artifact，然后为选定 target 的
`[[compile_group]]` / `[[link_target]]` 打印完整命令。默认使用
`default_target`。它不执行编译或链接，不创建 build 输出；只会生成 `.kpm` 下的
link prelude（若存在 `.ld` artifact）。

输出按依赖顺序包含每个 compile group 的每个源文件的 `cc -c ...` 命令、每个 archive 的
`ar rcs` 命令、每个 link target 的链接命令；binary 输出还会附带 `objcopy` 命令。
支持 static archive、`--whole-archive` 和 compile group 对 link target 的 `needs`
依赖；当前没有 package link requirements。详见 [docs/build-model.md](docs/build-model.md)。

### `kpm build [--target NAME]`

加载并校验 lock、target 配置和 vendor artifact，然后构建选定 target（默认使用 workspace 的 `default_target`）。

构建入口只有 build graph；target 没有 `[[compile_group]]` / `[[link_target]]` 时会明确报错。

新执行器按依赖顺序执行 compile/archive/link/objcopy。每个输出旁边写入 `.kpm-cmd` 签名；只有输出不存在、命令/直接输入变化、或 `-MMD`/`-MD` 依赖文件中的头文件更新时才重建。它创建对象目录、删除旧输出后重建，串行执行，不经过 shell，不调用外部 `ninja`。`kpm build` 仍然**不会自动执行 `sync`/`sync --update`**。

### `kpm clean [--target NAME]`

删除 build graph 生成的对象目录、archive、link 输出（含 binary target 的中间 `.elf`）以及对应的 `.kpm-cmd` 签名文件。默认清理 workspace 中所有 target；`--target NAME` 只清理一个 target。它不删除源码、`kpm.lock`、`.kpm/vendor` 或 package 产物。重复执行是安全的，输出会报告清理的 artifact 数量。

### `kpm run [--target NAME]`

先校验 lock 和 vendor，然后直接执行 target 的 `run` argv。**不会隐式 build**；`run` 也不再要求 `run.sh`。完整验证应使用 `kpm test-matrix` 或显式运行 `kpm build` 后再 `kpm run`。

### `kpm test-matrix`

按 workspace 中 target 的顺序，对每个 target 依次：

1. 调用 build graph 执行器；
2. build 成功后调用 run 命令。

一个 target 失败不会阻止后续 target 的构建；最后汇总失败数并返回非零。这是运行 QEMU 回归矩阵的入口，QEMU 参数、超时和退出码检查仍由 target 的 run argv 负责。

### `kpm list [--all]`

读取 workspace 的 `registry`（或 `KPM_REGISTRY`）指向的 `index.toml`，打印包名、
版本和 summary。默认每个包只显示最高版本；`--all` 显示所有版本。`list` 只读
registry，不会要求 `kpm.lock` 或 `.kpm/vendor` 存在。

### `kpm explain NAME[@VERSION] [--all]`

读取同一个 registry index，打印指定包或指定版本的 summary、description、
license、contract、repository、ref、support、dependencies 和 artifacts。默认显示
最高版本；`--all` 显示该包所有版本；`NAME@VERSION` 显示精确版本。`info` 是
`explain` 的别名。未知包或版本只会报错，不会触发构建或修改 workspace。

### `kpm tree`

从 `kpm.lock` 打印包的依赖树，例如：

```text
workspace kt-demo
`-- kb_kt 0.1.0 [kb-kt-1]
    `-- kt 0.1.0 [kt-host-1]
```

它读取的是 lock 中的依赖关系，不读取源码，也不会联网。

### `kpm doctor`

检查：

- workspace 元数据是否与 lock 一致；
- target 集合、架构/平台/启动协议和 build graph config hash 是否与 lock 一致；
- workspace package 集合和 source 字段是否与 lock 一致；
- vendor 中每个 artifact 是否存在，SHA-256 与大小是否一致；
- package 声明的 include 目录是否存在于 vendor；
- 依赖引用、版本约束、resolved 版本、自环和循环依赖；
- lock 中记录的 dirty source 警告。

它**不会**：

- 重新运行生成器（那是 `sync` 的职责）；
- 自动 fetch 或 clone Git source；
- 检查编译器版本或最终构建产物。

这些边界是第一阶段刻意保留的：`doctor` 是快速一致性检查，`sync` 是可能触发源操作和生成操作的“同步”命令。

---

## TOML 子集

避免引入外部解析库，`kpm` 自带一个小型 TOML 子集解析器，支持：

- `[section]` / `[[array-of-tables]]`；
- 字符串（双引号和单引号）、布尔值和整数；
- 数组，允许换行和注释；
- `#` 行注释。

不支持：inline table、dotted key、多行字符串、日期/时间、quoted key。生成的 manifest 和 lockfile 都只使用到支持的子集。

`kpackage.toml`、`kpm.toml` 和 target 文件对已知 section/key 做严格校验：拼错字段名或使用未支持的 section 会直接报错，不会被静默忽略。target 的 `[config]` 是例外，它允许任意合法环境变量名作为键。

---

## 当前已验证的使用方式

`make test` 使用临时 Git 仓库和本地 `git:` 源完成以下回归：

- 首次 `sync` 创建 lock、vendor 和依赖树；
- `doctor` 发现 vendor artifact 被篡改；
- `doctor` / `sync` 发现 target 配置变化；
- Git 提交变化在未执行 `--update` 时被 `sync` 拒绝；
- 脏源码被默认拒绝，`--allow-dirty` 记录警告；
- `tree` 展示包依赖关系；
- `list` / `explain` 从 `file://` 多版本 registry 读取索引，验证最高版本、`--all`、`NAME@VERSION` 和未知包/版本报错；
- `sync` 先获取全部 package source，再运行生成器；生成器可以读取依赖的 source 头文件；
- `init` 创建 kb hello 模板（含新 build graph、源码和 linker script，不含 Makefile/run.sh）；
  `add` 解析 registry 依赖或显式 source；
- target `[build]` / `[compile]` / `[commands].build` 均被拒绝；target 必须提供 build graph；
- `setup` 默认安装主机架构 musl 工具链，接受 `host` 选择，写 config、env.sh 和自动检测的 shell profile，重复运行不重复追加 source 行，`--qemu apt` 调用 apt-get；
- `clean` 删除指定或全部 target 的输出和对象目录，并保持幂等；
- `plan` 为每个 compile group 输出独立 flags，应用 package `build.cflags`，并为一个 target
  输出多个 link target、archive、link item 和依赖顺序；它不创建 build 输出；
- target 的 compile/link graph 改变后，`plan` 需要先 `kpm sync --update`；
- `build` 用新 graph 执行器构建、跳过 up-to-date 步骤，并在源文件变化后重建；
- `build`/`run` 只构建、运行指定 target；
- `test-matrix` 遍历多个 target；
- `git:` source 被克隆到 `.kpm/sources` 并按锁定 commit 使用；
- Bash 补全能列出命令、选项和 workspace target（包括通过 `-C` 指定 workspace）。

测试不访问外网，使用本机 `git` 和 `curl file://`。

## 当前限制

1. 一个 workspace 中每个 package 只能有一个 active 版本；不支持同时安装同一包的多个版本。`kpm add` 支持显式版本选择和基础依赖版本匹配，但不是完整求解器；已有的 workspace 包不会因 `add` 自动切换版本。
2. 依赖必须列在 workspace 中；`kpm add` 可以按 registry 自动补入，但 `sync` 本身不做传递依赖解析。
3. 所有 workspace package 需要支持所有 target；没有 target 级 package 过滤。
4. 所有 package source 会先获取；生成器仍按 workspace 中的 package 顺序执行，生成器之间不能依赖尚未生成的包产物。
5. artifact 只支持单个普通文件；不支持目录递归复制。
6. target 必须提供 build graph；没有 build graph 的 target 无法构建。一个 run argv；新 graph 可含多个 link target。
7. 本地 path source 必须是 Git 工作树；不支持无版本控制的目录。
8. 脏源码只能通过 `--allow-dirty` 显式记录，且不具可复现性。
9. `doctor` 不重跑生成器，不 fetch Git source，也不校验最终内核镜像。
10. registry 支持只读静态多版本 index 和服务端 Git 镜像；没有发布/认证、完整依赖求解、直接安装预生成产物和本地 registry 缓存。
11. 新 build graph 执行器是串行的，尚未并行化；也没有类似 Ninja 的高级调度能力。
12. 新 build graph 尚无 package link requirements；package-owned compile source 已通过 `[build].sources` 实现。
13. 新 build graph 没有 per-file 覆盖；不同 flags 的源文件需要拆成不同 compile group。
14. 当前选择 KPM 原生增量执行器，不引入外部 `ninja`；Ninja 源码 vendoring 保留为后续可选后端，工具链路径不进入 lock。
15. `kpm setup` 的 QEMU 安装当前只支持 `apt-get`（Debian/Ubuntu），不支持独立 QEMU 二进制下载；musl 工具链下载需要 `curl`，cache 当前用于 tarball 和工具链，不改变 workspace-local 的 `.kpm/vendor` / `.kpm/sources`。
16. `kpm setup` 只检查 host 的 `git`/`curl`/`tar`/`gzip`/`cc`/`ar`/`objcopy`/`make`/`python3` 并给出安装命令，不会自动安装这些基础构建工具。

## 与现有 k* 仓库的关系

kpm 本身不硬编码包名或目录布局；当前已经按下面的方式接入了 k* 生态：

- `ktypes` 仓库根目录有 `kpackage.toml`：它是没有生成器步骤的 header-only
  包，直接发布 `include/ktypes.h`；`kt`、`km`、`ks` 的
  `kpackage.toml` 都声明依赖它；
- `kt-demo` 根目录有 `kpm.toml`，`targets/x86_64-qemu-q35-multiboot1.toml`
  是当前 target；`kpm.lock` 提交入库，`.kpm/vendor/` 由 `kpm sync` 生成且不入库；
- `kt-demo/Makefile` 保留直接 `make` 入口；不经过 kpm 时使用 Makefile 内的回退
  flags，`kpm build` 则使用 target 中的新 build graph；
- `kt-demo` 的 target 使用 `[commands].run` 直接执行 QEMU，参数含
  `timeout`、`-machine q35,accel=kvm:tcg`（先 KVM、再 TCG 回退）和串口；
  `make run` 也使用同样的直接 QEMU 路径。

`kt-demo` 的目标配置由新的 `[[compile_profile]]` / `[[compile_group]]` /
`[[archive]]` / `[[link_target]]` build graph 驱动；直接 `make` 属于不经过 kpm 的
外部路径。`kpm build`、`kpm plan` 使用新 graph；`kpm run` 执行 target 的 run argv。
构建结果已在 QEMU 下验证通过。

后续接入 `kb` 等包时，只需要在包仓库增加 `kpackage.toml`，在 workspace 的
`[[package]]` 中登记 source，并在 target 中配置依赖的构建/运行命令；如果
同一个包需要按架构提供不同文件集，先拆成不同 package（如 `kb-x86_64`、
`kb-aarch64`）或等待后续版本的 per-target artifact 支持。

`kpm` 本身不需要知道 ktypes、kt/km/ks 或 kb 的具体名称或目录布局；它完全由
manifest、target 和 workspace 驱动。
