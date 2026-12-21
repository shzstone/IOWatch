# IOWATCH v8.2.0

**Linux 物理磁盘 I/O 与休眠唤醒根因分析工具**

[English](README.md) | [简体中文](README_zh.md)

[![Platform](https://img.shields.io/badge/platform-Linux-blue.svg)](#运行环境)
[![Language](https://img.shields.io/badge/language-C11-orange.svg)](#编译与安装)
[![Dependencies](https://img.shields.io/badge/dependencies-零第三方依赖-brightgreen.svg)](#编译与安装)
[![Version](https://img.shields.io/badge/version-v8.2.0-informational.svg)](#)

**IOWATCH** 是一款专为 NAS、HomeLab 与 Linux 存储服务器打造的**单文件、零外部依赖** C 语言诊断工具。它在**自身绝不唤醒硬盘**的前提下，精准回答一个核心问题：

> **到底是谁（哪个进程、systemd 服务、Docker/LXC 容器、哪个具体文件）正在真实读写物理磁盘，或者把休眠中的硬盘唤醒了？**

---

## 为什么需要 IOWATCH？

排查机械盘无法休眠或异常 I/O 时，传统工具往往力不从心：
- **页缓存噪音极大**：`inotify` / 传统文件监控会把命中内存 Page Cache 的读取也当成磁盘活动刷屏，实际上硬盘纹丝不动。
- **异步回写断层**：进程把数据写进内存后就退出了，5～30 秒后才由 `kworker` / `jbd2` / `btrfs` 刷盘，普通块层工具只能看到内核线程，找不到真正元凶。
- **休眠安全探测刷屏**：NAS 服务每隔 30～60 秒就会执行 `hdparm -C` 或 `smartctl -n standby`。这些动作**不会唤醒休眠中的硬盘**，却会被普通监控统计成“嫌疑第一名”，淹没真正的问题。
- **同盘兄弟分区与 Swap 盲区**：哪怕目标挂载点毫无动作，同一块物理磁盘上的其他分区或 Swap 照样会阻止整盘停转。

**IOWATCH** 通过 **隔离内核 `ftrace` 实例**（内核态过滤 `block_rq_issue` + `writeback_dirty_inode`）、**`fanotify`** 文件路径关联、**`/proc/diskstats`** 物理真值校验以及 **OpenZFS TXG** 追踪，输出干净、准确、可直接落地的根因报告。

---

## 实测效果截图（4 盘 Btrfs NAS 真实抓包）

### 1. 干净的静默观测与无害探测自动过滤
硬盘无数据读写时，工具自动过滤 `hdparm -C` 与 `smartctl -n standby` 等休眠安全探测（`SafeProbes(ignored): 32`），到达阈值后准时进入绿色 `IDLE` 状态，并按周期输出实时阶段小结、原子更新磁盘 `.summary.txt`。

![静默监控与实时阶段小结](images/01-idle-monitoring.jpg)

### 2. 毫秒级精准捕获唤醒元凶
在连续静默 12 分 34 秒后，`filemgr_serv`（`[svc:filemgr_serv]`）触发 `sda` 物理读操作——实时流立刻高亮 **`WAKEUP!`**，明确标出静默时长、磁盘、字节数、PID 及所属 systemd 服务；按下 `Ctrl+C` 后安全排空缓冲区并生成完整总结。

![实时捕获磁盘唤醒元凶](images/02-wakeup-captured.jpg)

### 3. 结构化最终问题诊断报告
无论是 `Ctrl+C`、`SIGTERM`、`SIGHUP`、`SIGQUIT` 还是预设时长到期，均保证输出 6 大板块完整总结：物理 `diskstats` 真值、休眠健康度（静默占比 98.4%、MTBW）、核心结论（TL;DR）、嫌疑进程排名（含影响占比进度条与触发节奏 `~4s`）、唤醒时间线与落地优化建议。

![最终根因诊断报告](images/03-final-report.jpg)

---

## 核心特性

- **自身绝对零唤醒**：运行期间只读取内核内存态接口（`/proc/*`、`/sys/*`、`tracefs`），绝不对目标挂载点执行任何目录扫描；日志默认保存在监控盘之外的 `/tmp`（若 `/tmp` 在监控盘上则自动切入内存盘 `/dev/shm`）。
- **私有隔离 `ftrace` 实例**：自动创建 `/sys/kernel/tracing/instances/iowatch_<pid>` 并读取**全 CPU** 通道，在内核态按目标设备号过滤，既不污染系统全局 trace，也不遗漏多核 I/O。
- **智能过滤“不唤醒硬盘”的探测**：自动识别 `0 B` 电源探测（`hdparm -C`、`ATA 0xE5 CHECK POWER MODE`）以及带 `-n standby` / `-n sleep` / `-n idle` 参数的 `smartctl`/`smartd`（不刷屏、不进排名、不打断 `IDLE` 计时）；同时对**未加保护**的 SMART 轮询单独标出 `IOCTL` 并告警。
- **异步回写与 `mmap()` 归因**：将 `jbd2`、`flush`、`kworker`、`xfsaild`、`txg_sync` 的刷盘动作精确回溯至此前弄脏页缓存的用户进程，并给出置信度百分比。
- **容器与服务作用域识别**：自动解析 Docker 容器名、Podman、LXC/Proxmox CT 以及宿主机 `systemd` 服务单元（如 `[svc:filemgr_serv]`、`[ct:jellyfin]`）。
- **复杂存储拓扑全支持**：自动穿透识别 LVM、MD RAID、dm-crypt/LUKS、Btrfs 多盘阵列与 OpenZFS 池（`zpool status -P` + `txgs` 提交），自动标出同盘兄弟分区与 Swap 分区/文件。
- **全场景日志与问题总结保障**：
  - 支持定时输出**实时阶段小结**（`-S`，默认 60 秒）及随时 `kill -USR1 <pid>` 触发即时快照。
  - 每次检查点**原子写入** `.summary.txt`，防止意外中断丢失汇总。
  - 除 `kill -9` 外，任何退出方式均保证排空队列并生成完整日志与总结。
  - 支持易读 `.log`（文末自动附带完整报告）及纯净标准 RFC-4180 `.csv`（`-o out.csv`）。
- **中英双语自动适配**：根据系统 `LANG` 自动切换中英文，也可通过 `-L cn` / `-L en` 手动指定。

---

## 运行环境

- **系统**：Linux（需支持 `fanotify`；建议开启 `tracefs`/`debugfs` 以获得完整块层精确归因，不支持时自动降级为 `/proc/diskstats` + `/proc/<pid>/io` 核验模式）
- **权限**：需要 `root`（`sudo`）权限以访问 `fanotify` 与 `tracefs`
- **编译环境**：`gcc` 或 `clang` + `pthread`（零第三方库依赖）

---

## 编译与安装

```bash
gcc -O2 -Wall -Wextra -pthread iowatch.c -o iowatch
sudo install -m 0755 iowatch /usr/local/bin/iowatch
```

---

## 快速上手

```bash
# 1. 先探测底层物理磁盘、同盘兄弟分区、Swap 与挂载参数（不启动采集）
sudo iowatch -t /volume1

# 2. 交互式实时分析（自动保存日志与总结到 /tmp 或 /dev/shm，Ctrl+C 自动生成完整报告）
sudo iowatch /volume1

# 3. 排查机械盘无法休眠：监控 30 分钟，静默 120 秒后抓取唤醒元凶，每 60 秒刷新阶段小结
sudo iowatch -e 30m -I 120 -S 60 /mnt/hdd

# 4. 后台彻夜监控 8 小时，输出标准 CSV + 独立 .summary.txt 总结
sudo iowatch -D -e 8h -o /tmp/hdd_audit.csv /mnt/hdd

# 5. 运行期间随时发送 USR1 信号打印一次实时诊断总结（不中断监控）
sudo kill -USR1 $(pidof iowatch)
```

---

## 命令行参数说明

| 参数 | 说明 | 默认值 |
| :--- | :--- | :--- |
| `-L, --lang <cn\|en>` | 界面语言（`cn` 中文 / `en` 英文） | 自动跟随 `LANG` |
| `-o, --output <文件>` | 指定详细日志路径（`.csv` 输出标准 CSV，否则为易读 `.log`） | 自动存入 `/tmp` 或 `/dev/shm` |
| `--report <文件>` | 单独指定总结报告路径 | `<日志前缀>.summary.txt` |
| `--no-log` | 禁用默认自动日志文件（仅屏幕输出） | 关闭 |
| `-e, --duration <时长>` | 运行时长（如 `30s`、`10m`、`1h`、`2d`） | 持续运行 |
| `-s, --start <时间>` | 定时启动（`+30s`、`+10m`、`+2h` 或 `YYYYMMDDHHMM`） | 立即启动 |
| `-r, --roll <间隔>` | 详细日志按周期滚动（`30m`、`1h`、`1d`） | 关闭 |
| `-D, --daemon` | 后台守护模式（`kill <pid>` 时同样刷盘并输出总结） | 关闭 |
| `-i, --interval <秒>` | 实时同类突发事件合并窗口秒数（`0` 表示逐条原始输出） | `1` |
| `--raw` | 等价于 `-i 0`（关闭实时合并） | 关闭 |
| `-S, --summary <秒>` | 实时阶段小结 & 磁盘报告检查点刷新间隔（`0` 关闭屏显） | `60` |
| `-I, --idle <秒>` | 静默/待机判定阈值秒数，用于捕获 `WAKEUP!` 唤醒源 | `60` |
| `-R, --read` | 额外通过 `fanotify` 捕获文件层读路径（块层读默认已监控） | 关闭 |
| `-m, --min-bytes <字节>` | 实时屏幕仅显示不小于该字节数的事件 | `0` |
| `-p, --pid <PID>` | 仅实时展示指定 PID | 全部 |
| `-P, --process <名称>` | 仅实时展示进程名包含该关键字的事件 | 全部 |
| `-x, --exclude <p1,p2>` | 实时屏蔽指定进程名（逗号分隔） | 无 |
| `--show-cache` | 实时显示纯页缓存命中事件 | 隐藏 |
| `--show-probes` | 实时显示休眠安全的无害探测（`hdparm -C` / `smartctl -n standby`） | 隐藏 |
| `-q, --quiet` | 静默模式（隐藏实时流，退出或 `Ctrl+C` 时仍打印完整总结） | 关闭 |
| `--no-color` | 禁用 ANSI 彩色输出 | TTY 自动启用 |
| `--ascii` | 仅使用纯 ASCII 边框符号 | Unicode |
| `-t, --test` | 仅探测磁盘拓扑与静态环境诊断后退出 | 关闭 |
| `-d, --debug` | 打印详细调试信息到 `stderr` | 关闭 |
| `-h, --help` | 显示帮助信息 | — |

---

## 事件类型标签说明

| 标签 | 含义 |
| :--- | :--- |
| `WRITE` | 物理磁盘写入（`W`）或刷盘（`F`） |
| `READ` | 物理磁盘读取（`R`） |
| `META` | 元数据 / `atime` 写入 |
| `SYNC` | 显式同步屏障 / 缓存刷新请求 |
| `TRIM` | 块设备丢弃 / TRIM（`D`） |
| `IOCTL` | 未受 `-n standby` 保护的 SMART/SCSI 设备透传查询 |
| `PROBE` | 休眠安全的 `0 B` 电源/就绪探测（默认过滤，可加 `--show-probes` 查看） |
| `SWAP` | 落在监控物理盘上的 Swap 交换区读写 |
| `SIBLING` | 同块物理磁盘上的其他兄弟分区产生的 I/O |
| `GHOST` | 无对应文件层记录的底层块设备/内核自主活动 |
| `IDLE` | 监控磁盘已连续静默达到 `-I` 阈值 |
| `WAKEUP!` | 磁盘处于 `IDLE` 静默状态后被首次唤醒的真实物理 I/O |
