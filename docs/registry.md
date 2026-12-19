# Registry 与包查询

当前 k* 生态使用一个只读的静态 registry：

```text
https://cxc.net.cn/kpm/index.toml
```

`kpm list`、`kpm explain NAME` 和 `kpm add NAME` 读取这个索引。当前提供包目录、
包说明和从服务端 Git 镜像添加包源；还没有发布、认证、多版本求解或预生成产物。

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
kpm list
kpm explain kb
kpm add kb
```

`list` 输出包名、版本和 summary。`explain` 输出 summary、description、
license、contract、repository、支持平台、依赖和 artifact。`info` 是
`explain` 的别名。

`add` 默认从 registry 找到包，把 `repository` 转成 `git:` source 写入
`kpm.toml`，并递归加入 registry 声明的依赖。`--no-deps` 只添加请求的包；
`--source path:...|git:...` 为请求的包指定 source，但只添加这一个包，不自动
补依赖。`add` 不生成 lock/vendor，之后仍需执行 `kpm sync`。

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
`repository`；`description` 和各个数组字段可选。`repository` 是 `kpm add`
使用的 source；`dependencies` 和 `artifacts` 目前是展示用字符串数组。

## 当前部署

- 索引文件放在服务器的 `/srv/kpm/index.toml`；
- 每个包的只读 Git 镜像放在 `/srv/kpm/git/<name>.git`，当前由 nginx 的
  `/kpm/` 映射提供，URL 形如 `https://cxc.net.cn/kpm/git/kb.git`；
- 索引中的 `repository` 已指向这些镜像；`kpm add` 会生成对应的 `git:` source；
- 公共读取地址是 `https://cxc.net.cn/kpm/index.toml`；
- 更新索引和 Git 镜像目前需要维护者手工重新发布，尚无 `kpm publish`。

## 尚未实现

- 多版本索引和版本求解；
- 直接下载/安装预生成 artifact（当前 `sync` 会从 Git source 克隆并重新生成）；
- 发布者认证、签名和访问控制；
- README、changelog 和包文档的分发；
- 本地 registry 缓存。
