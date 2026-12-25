# Hy4-Flash SM89 TP4 关闭阶段 SEGV —— 根因、变通方案与验证

[English](README.md) | 简体中文

本仓库记录 Hy4-Flash SM89 TP4 部署（Flare v0.7.10）中可复现的关闭阶段 `SIGSEGV`、闭源 NVIDIA 用户态驱动 `libcuda.so.615.71.09` 中的根因、一个最小独立 CUDA Driver API 复现程序、一个 Flare 侧变通补丁，以及该补丁的验证/部署证据。

## 概要

| 项目 | 结果 |
|---|---|
| 症状 | `hy4-flare` 关闭期间间歇性出现 `SIGSEGV`（或挂起），位于 `libcuda.so.615.71.09` 的 `cuCtxDestroy_v2` 内 |
| 根因 | 闭源 `libcuda.so.615.71.09` 中的释放后使用（use-after-free）：一个 4 字节映射 pinned-host `cuMemHostAlloc(size=4, flags=3)` 缓冲区在跨上下文流等待后，于 `cuMemFreeHost` 之后留下孤儿 child records；`cuCtxDestroy_v2` 随后解引用已释放的父记录 |
| Flare 触发点 | `Engram::Staging.ready`：8 × 4 字节映射主机缓冲区（4 tables × 2 frames × 1 lane），被全部 4 个 rank 上下文等待 |
| 崩溃点 | `libcuda.so.615.71.09` ELF 偏移 `0x4637da`、`0x46878e`、`0x380b70`；在 `0x463396` 处观察到挂起 |
| 修复 | A1：为每个等待 rank 分配一个 `ready` 映射，在该 rank 的 `execution_context` 中分配（owner == waiter），消除跨上下文等待 child records |
| 补丁 | [`patch/hy4-engram-per-rank-ready.patch`](patch/hy4-engram-per-rank-ready.patch)，SHA-256 `b0367e5e4da8c0e6b21c0ce0295dd261487958ab07cbbaa6bf0abd886c923f05` |
| 基线 | Flare v0.7.10（`94820e10a32ce33f981276e3a321e67b62901800`）+ Hy4 runtime port（`89b7ab26c21bf85db1f97ecb5d36b6cc5a55b5a2`） |
| 验证 | gdb zero-UAF 门禁（`child_skip=0`，`free_with_children=0`）；debug 5/5 perturb + 10/10 default；stripped 生产产物 10/10 default + 2/2 perturb；14/14 warm；0 次内核 segfault |
| 部署 | 2026-12-25 维护窗口：备份、原子安装、网关重启、最终健康检查全部通过 |
| 复现程序 | 2 上下文 / 1 ready 缓冲区 / 2 个等待者：`CHILD_SKIP=1`，在 `MALLOC_PERTURB_=165` 下于 `libcuda` base + `0x4637da` 确定性触发 `SIGSEGV` |

## 事件时间线

- **2026-12-23**：v0.7.10 上线后观察到关闭阶段 `SIGSEGV`；内核日志记录到间歇性的 `libcuda.so.615.71.09` 故障。
- **2026-12-24**：实时 gdb 捕获将崩溃定位到 `cuCtxDestroy_v2`；VMM/P2P 拆除、模块卸载、只读共享主机 KV 和 ABI 假设均经测试并被排除。
- **2026-12-25 凌晨**：诊断将所有 24 次 child-skip 命中映射到 8 个 `Engram::Staging.ready` 缓冲区；独立 `ctxprobe_wait` 在 `MALLOC_PERTURB_=165` 下 16/16 复现崩溃。
- **2026-12-25 09:44–10:34**：22 例绕过矩阵选定 A1；隔离 debug 和 stripped 构建通过验证；补丁在维护窗口部署，生产环境验证健康。

完整时间线：[`docs/timeline.md`](docs/timeline.md)。

## 根因（概要）

`cuMemHostAlloc(size=4, PORTABLE|DEVICEMAP)` 创建映射的 pinned-host 分配 `H`。驱动的传播路径（`0x3431e0`）为每一个其他兼容 context/engine 条目创建一个父记录 `P`（4 上下文 → 3 个 `P`；2 上下文 → 1 个 `P`）。跨上下文 `cuStreamWaitValue32_v2`/`cuStreamWriteValue32_v2` 操作在 `P` 下创建子记录 `C`，其 flags 为 `C_B+0x132 = 0x80`、`C+0x168 = P`。在 `cuMemFreeHost` 时，驱动在 `0x468842/0x46884f` 释放 `P`，但在 `0x468751` 处跳过子记录 `C`，因为 `0x80` 缺少 `0x2` 位，导致 `C+0x168` 悬空。随后 `cuCtxDestroy_v2` 遍历孤立 `C` 并解引用已释放的 `P`，根据分配器复用情况产生 NULL/毒指针故障或自旋锁挂起。

命中公式：每个 4 字节 ready 缓冲区 `max(0, wait_contexts - 1)`。生产环境：4 contexts × 8 ready buffers × (4 − 1) = 24 hits。`MALLOC_PERTURB_=165` 使独立复现程序确定性触发。

详情、指针链、崩溃指令解码和被排除的假设：[`docs/root-cause-analysis.md`](docs/root-cause-analysis.md)。

## 修复（概要）

A1 将每个 staging 帧的单个 4 字节 `ready` word 拆分为每个等待 rank 一个映射主机缓冲区，在该 rank 的 `execution_context` 为当前时分配。主机信号将 generation 写入每个 per-rank word；每个 rank 只等待自己的 word，因此 `owner == waiter`。这消除了跨上下文等待 child records，并将 `CHILD_SKIP` / `FREE_A_WITH_CHILDREN` 降至 0，同时不改变同步语义或拆除顺序。

为何选择 A1 而非其他方案（B1/B2/B3/C1/C2/D）：[`docs/fix.md`](docs/fix.md)。该补丁修改 `helios/src/` 下 4 个文件，并为每个模型增加 128 字节主机内存（4 × 8 × 4 B）。

## 仓库结构

| 路径 | 内容 |
|---|---|
| [`README.zh-CN.md`](README.zh-CN.md) | 本 README 的简体中文版本 |
| [`docs/root-cause-analysis.md`](docs/root-cause-analysis.md) | 技术根因、指针链、崩溃偏移、被排除的假设、环境 |
| [`docs/timeline.md`](docs/timeline.md) | 2026-12-23 → 2026-12-25 的发现、根因、矩阵、补丁、验证、部署 |
| [`docs/fix.md`](docs/fix.md) | A1 设计、变更文件、补丁应用/构建说明、A1 与 B/C/D 矩阵 |
| [`reproducer/ctxprobe_wait.c`](reproducer/ctxprobe_wait.c) | 独立 CUDA Driver API 复现程序（来自归档证据的精确副本） |
| [`reproducer/compile-and-run.sh`](reproducer/compile-and-run.sh) | 构建脚本与精确的 2-context/1-ready/2-wait 运行命令 |
| [`reproducer/README.md`](reproducer/README.md) | 复现程序用法、预期的 `CHILD_SKIP=1` + `SIGSEGV`、驱动版本注意事项 |
| [`reproducer/gdb_count.py`](reproducer/gdb_count.py), [`reproducer/capture_case.gdb`](reproducer/capture_case.gdb) | 可选的 gdb 插桩，用于命中计数器和崩溃回溯 |
| [`patch/hy4-engram-per-rank-ready.patch`](patch/hy4-engram-per-rank-ready.patch) | 精确的 A1 补丁（4 个文件） |
| [`validation/SUMMARY.md`](validation/SUMMARY.md) | 脱敏的 22 例绕过矩阵摘要 |
| [`validation/VALIDATION.md`](validation/VALIDATION.md) | 脱敏的隔离 debug 与 stripped 产物验证报告 |
| [`validation/DEPLOYMENT.md`](validation/DEPLOYMENT.md) | 脱敏的维护窗口部署报告 |
| [`SECURITY.md`](SECURITY.md) | 脱敏/安全说明与报告指引 |
| [`LICENSE`](LICENSE) | Apache License 2.0 |

## 复现

要求：Linux x86-64、CUDA driver 头文件与 `libcuda`（使用 `libcuda.so.615.71.09` / CUDA 13.4 UMD 测试）、`--context-mode device` 至少需要 2 块 GPU，以及维护窗口中的空闲 GPU。

```bash
cd reproducer
./compile-and-run.sh
# equivalent manual build + run:
gcc -O2 -Wall -o ctxprobe_wait ctxprobe_wait.c -I/usr/local/cuda/include -lcuda
MALLOC_PERTURB_=165 ./ctxprobe_wait \
  --contexts 2 --context-mode device --ctx-flags 0x18 \
  --ready 1 --wait-contexts 2 --cycles 1
```

预期：1 次 `CHILD_SKIP` 和 1 次 `FREE_A_WITH_CHILDREN` 命中，随后在 `cuCtxDestroy_v2` 内、`libcuda` base + `0x4637da` 处触发 `SIGSEGV`（故障地址接近 `0x960`）。偏移与行为特定于该驱动版本；见 [`reproducer/README.md`](reproducer/README.md)。

## 应用修复并构建

该补丁适用于已应用 Hy4 runtime port 的 Flare v0.7.10 源码树（基线提交见上），须在包含 `helios/` 的仓库根目录执行：

```bash
git apply --check /path/to/hy4-engram-per-rank-ready.patch
git apply /path/to/hy4-engram-per-rank-ready.patch
cargo build --release --bin flare --manifest-path flare-cli/Cargo.toml --offline
```

部署说明以及已验证构建的精确产物哈希见 [`docs/fix.md`](docs/fix.md) 和 [`validation/DEPLOYMENT.md`](validation/DEPLOYMENT.md)。

## 验证要点

- **绕过矩阵（22 例）**：A1 per-context（`A1_perctx_c4_r1`、`A1_perctx_c4_r8`）与 D event/copy sync 均为 CLEAN，`CHILD_SKIP=0` / `FREE_A_WITH_CHILDREN=0`；A2、B1/B2 shared、B3、C1 和 C2 崩溃，命中 1/1 至 24/24。
- **隔离 debug 构建**：gdb 门禁 `child_skip=0`、`free_with_children=0`；5/5 次 `MALLOC_PERTURB_=165` + 10/10 次默认压力运行均干净；warm 14/14，耗时 4.35–4.39 s；0 次内核 segfault。
- **Stripped 生产产物**（`d6b69dea…`）：10/10 默认 + 2/2 perturb 干净；warm 14/14，耗时 4.33–4.57 s；0 次内核 segfault。
- **部署后**：网关 `/health` OK，Hy4-Flash `ready`，服务 `active/Result=success`，backend health ok，4 块 GPU 均为 48517 MiB，warm 14/14，`journalctl -k` segfaults = 0。

## 免责声明与归属

- 该故障是**闭源** `libcuda.so.615.71.09` 中的用户态释放后使用。该补丁是 **Flare 侧变通方案**，用于规避触发模式；它**不**修复驱动。任何驱动或 CUDA 升级都必须使用复现程序和验证门禁重新测试。
- 测试环境使用从公共仓库 [`Duanyll/open-gpu-kernel-modules`](https://github.com/Duanyll/open-gpu-kernel-modules) 下载并以 48 GB / P2P 解锁在本地重新构建的开放 NVIDIA 内核模块（615.71.09），配合原版闭源 615.71.09 / CUDA 13.4 用户态库。仍需在 stock NVIDIA 驱动上测试，以排除与重新构建内核模块的任何交互。
- 崩溃偏移和指令序列特定于 `libcuda.so.615.71.09`，在其他驱动版本中可能不同。
- 复现程序会创建 CUDA 上下文和 pinned 主机内存，并预期使调用进程崩溃。请仅在获批维护窗口内的空闲 GPU 上运行。
- 这是一份独立的事件报告，与 NVIDIA 或上游 Flare/Hy4 项目所有者无关联，也未获其认可。第三方名称和商标归各自所有者所有。

安全与脱敏说明：[`SECURITY.md`](SECURITY.md)。

## 许可证

依据 [Apache License, Version 2.0](LICENSE) 授权。完整文本见 [`LICENSE`](LICENSE)。
