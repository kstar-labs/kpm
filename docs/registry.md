# Registry 与包查询

当前 k* 生态使用一个只读的静态 registry：

```text
https://cxc.net.cn/kpm/index.toml
```

`kpm list`、`kpm explain NAME[@VERSION]` 和 `kpm add NAME[@VERSION]` 读取这个索引。当前提供多版本包
目录、包说明和从服务端 Git 镜像添加包源；还没有发布、认证、完整依赖求解或预生成
产物。

## 配置

在 workspace 的 `kpm.toml` 中设置 base URL：

```toml
[workspace]
name = "kt-demo"
default_target = "x86_64-qemu-q35-multiboot1"
targets = ["targets/x86_64-qemu-q35-multiboot1.toml"]
registry = "https://cxc.net.cn/kpm"
```

`kpm` 会在 base URL 后追加 `/index.toml`。字段缺省时使用
`https://cxc.net.cn/kpm`；环境变量 `KPM_REGISTRY` 优先于 workspace 字段，
便于本地验证：

```sh
KPM_REGISTRY="file:///tmp/registry" kpm list
```

`registry` 是查询配置，不写入 `kpm.lock`。`kpm init` 会写入默认地址。

## 命令

```sh
kpm list                  # 每个包只显示最高版本
kpm list --all            # 显示所有版本
kpm explain kb            # 默认显示最高版本
kpm explain kb --all      # 显示所有版本
kpm explain kb@0.4.0      # 显示指定版本
kpm add kb                # 添加最高版本
kpm add kb@0.4.0          # 添加或切换指定版本
kpm add kb --version '^0.4'  # 按约束选择最高匹配版本
```

`list` 默认每个包只显示最高版本；`--all` 显示全部版本。`explain` 默认显示最高
版本，`--all` 显示该包所有版本，`NAME@VERSION` 显示精确版本；`info` 是
`explain` 的别名。

`add` 默认从 registry 选择最高版本，`NAME@VERSION` 选择精确版本，`--version`
按 semver 约束选择最高匹配版本。选中版本后，kpm 把 `repository` 和可选 `ref`
转成 `git:` source 写入 `kpm.toml`，并递归加入 registry 声明的依赖；依赖也选择
满足约束的最高版本。`NAME@VERSION` 或 `--version` 可以更新 workspace 中已有的同名
包；不带版本选择器的 `add` 遇到已存在的包会报错。`--no-deps` 只添加请求的包；
`--source path:...|git:...` 为请求的包指定 source，但不查询依赖，也不能和版本
选择器组合。

`add` 不生成 lock/vendor，之后仍需执行 `kpm sync`。`sync` 本身不选择版本，只锁定
`kpm.toml` 中的精确 source。当前 workspace 中一个包只能有一个 active 版本；已经在
workspace 中的依赖不会因 `add` 自动切换版本。

## 索引格式

索引使用 kpm 的 TOML 子集：

```toml
registry_version = 1

[[package]]
name = "kb"
version = "0.4.0"
summary = "Early boot, platform handoff, CPU bring-up and power control library."
description = "Multiboot1, raw ARM64 Image, and RISC-V SBI entry; boot info v1; early debug; AP bring-up; reset/poweroff; linker fragments."
license = "MIT"
contract = "kb-1"
repository = "https://cxc.net.cn/kpm/git/kb.git"
arch = ["x86_64", "aarch64", "riscv64"]
platform = ["qemu-q35", "qemu-virt"]
boot = ["multiboot1", "arm64-image", "sbi"]
dependencies = ["ktypes ^0.1"]
artifacts = ["include/kb.h", "linker/kb_boot.ld", "linker/kb_boot_aarch64.ld", "linker/kb_boot_riscv64.ld"]
```

必需字段是 `name`、`version`、`summary`、`license`、`contract`、
`repository`；`description`、`ref` 和各个数组字段可选。`repository` 是 `kpm add`
使用的 source；如果提供 `ref`，kpm 会生成 `git:<repository>#<ref>`。`ref` 支持
分支、标签或提交。

同一个 `name` 可以出现多条不同 `version` 的记录；读取时按名称升序、版本降序
排列。存在多个版本时，每条记录都必须提供非空的 `ref`，否则无法保证版本和实际
源码的对应关系；相同 `name` + `version` 重复出现会被拒绝。`dependencies` 用于
`kpm add` 的依赖版本匹配；`artifacts` 目前是展示用字符串数组。

## 当前部署

- 索引文件放在服务器的 `/srv/kpm/index.toml`；
- 每个包的只读 Git 镜像放在 `/srv/kpm/git/<name>.git`，当前由 nginx 的
  `/kpm/` 映射提供，URL 形如 `https://cxc.net.cn/kpm/git/kb.git`；
- 索引中的 `repository` 已指向这些镜像；`kpm add` 会生成对应的 `git:` source；
- 多版本条目通过 `ref` 固定到对应提交；当前 `ks` 有 `0.3.0` 和 `0.5.0` 两个版本，`kproc` 为 `0.4.0`；
- 公共读取地址是 `https://cxc.net.cn/kpm/index.toml`；
- 更新索引和 Git 镜像目前需要维护者手工重新发布，尚无 `kpm publish`。

## 尚未实现

- 同时安装同一个包的多个版本（一个 workspace 中一个包只有一个 active 版本）；
- 完整依赖求解器；当前 `kpm add` 为新加入的包选择最高匹配版本，已有 workspace 包不会自动切换；
- 直接下载/安装预生成 artifact（当前 `sync` 会从 Git source 克隆并重新生成）；
- 发布者认证、签名和访问控制；
- README、changelog 和包文档的分发；
- 本地 registry 缓存。
