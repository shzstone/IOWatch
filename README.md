# IOWATCH v8.6.0

**Linux Physical Disk I/O & Wakeup Root-Cause Analyzer**

[English](README.md) | [简体中文](README_zh.md)

[![Platform](https://img.shields.io/badge/platform-Linux-blue.svg)](#requirements)
[![Language](https://img.shields.io/badge/language-C11-orange.svg)](#build--install)
[![Dependencies](https://img.shields.io/badge/dependencies-zero%20external%20libs-brightgreen.svg)](#build--install)
[![Version](https://img.shields.io/badge/version-v8.2.0-informational.svg)](#)

**IOWATCH** is a zero-dependency, single-file C diagnostic tool built for NAS servers, home labs, and Linux storage nodes. It answers one concrete question accurately without waking up your drives itself:

> **Which exact process, systemd service, container, or file is actually hitting the physical disks or waking them up from standby?**

---

## Why IOWATCH?

Conventional tools (`iotop`, `fatrace`, `inotifywait`) fall short when diagnosing HDD spindown / sleep issues:
- **Page Cache Noise**: Reading a cached file never touches the physical disk, yet file-layer watchers report it as disk activity.
- **Delayed Async Writeback**: A process writes dirty pages to RAM, exits, and `kworker` / `jbd2` / `btrfs` flushes them 5–30 seconds later—block-layer tools only blame the kernel thread.
- **Sleep-Safe Polling Clutter**: NAS daemons run `hdparm -C` or `smartctl -n standby` every 30–60 seconds. Those probes do **not** wake sleeping drives, yet naive block traces drown real culprits in false positives.
- **Sibling Partitions & Swap**: Another partition or swap area on the same physical drive keeps the platters spinning even when your target mount is idle.

**IOWATCH** combines an **isolated kernel `ftrace` instance** (kernel-filtered `block_rq_issue` + `writeback_dirty_inode`), **`fanotify`** file-to-inode correlation, **`/proc/diskstats`** ground truth, and **OpenZFS TXG** tracking to deliver clean, accurate, actionable root-cause analysis.

---

## Screenshots (Real NAS Run on 4× HDD Btrfs)

### 1. Clean Idle Tracking & Automatic Safe-Probe Filtering
During quiet periods, `iowatch` suppresses `hdparm -C` and `smartctl -n standby` noise automatically (`SafeProbes(ignored): 32`), transitions cleanly into `IDLE`, and periodically outputs live mini-summaries while atomically updating `.summary.txt`.

![Clean Idle Monitoring](images/01-idle-monitoring.jpg)

### 2. Catching the Exact Wakeup Culprit in Real Time
After 12m 34s of zero data I/O, `filemgr_serv` (`[svc:filemgr_serv]`) triggers a physical read on `sda`—immediately flagged as `WAKEUP!` with idle duration, disk, byte size, PID, and service scope. Pressing `Ctrl+C` triggers a clean buffer drain and full report generation.

![Real-Time Wakeup Captured](images/02-wakeup-captured.jpg)

### 3. Comprehensive Final Root-Cause Report
On `Ctrl+C`, `SIGTERM`, `SIGHUP`, `SIGQUIT`, or scheduled duration expiry, `iowatch` outputs a structured 6-section diagnosis: physical `diskstats` truth, sleep health metrics (98.4% quiet, MTBW), TL;DR root cause, ranked culprits with impact bars and cadence (`~4s`), wakeup timeline, and tailored recommendations.

![Final Diagnostic Report](images/03-final-report.jpg)

---

## Key Features

- **Zero Disk Self-Wakeup**: Reads only in-memory kernel interfaces (`/proc/*`, `/sys/*`, `tracefs`). Never probes subdirectories on monitored mounts, and automatically places logs off-disk (`/tmp` or RAM `/dev/shm` if `/tmp` is on the monitored disk).
- **Isolated `ftrace` Instance**: Creates a private `/sys/kernel/tracing/instances/iowatch_<pid>` instance with kernel-side device filtering across **all CPUs**—never pollutes global tracing buffers or misses multi-core I/O.
- **Smart Sleep-Safe Probe Filtering**: Automatically detects and ignores non-waking `0 B` ATA/SCSI probes (`hdparm -C`, `ATA 0xE5 CHECK POWER MODE`) and `smartctl`/`smartd` invocations protected by `-n standby` / `-n sleep` / `-n idle` (while exposing unprotected SMART polling as `IOCTL`).
- **Async Writeback & `mmap()` Attribution**: Correlates kernel writeback threads (`jbd2`, `flush`, `kworker`, `xfsaild`, `txg_sync`) back to the user process that dirtied the page cache within the dirty window, with confidence percentages.
- **Container & Service Scope Resolution**: Identifies Docker container names, Podman, LXC/Proxmox CTs, and host `systemd` services (`[svc:filemgr_serv]`, `[ct:jellyfin]`).
- **Full Topology Discovery**: Resolves LVM, `md` RAID, `dm-crypt`/LUKS, Btrfs multi-disk arrays, and OpenZFS pools (`zpool status -P` + `txgs` commits), while highlighting same-disk sibling partitions and swap devices.
- **Always-On Summaries & Logs**:
  - Live periodic mini-summaries (`-S`, default 60s) + instant on-demand snapshots via `kill -USR1 <pid>`.
  - Atomic `.summary.txt` checkpoint updates on disk.
  - Guaranteed full summary & log flush on `Ctrl+C`, `SIGTERM`, `SIGHUP`, `SIGQUIT`, and duration completion (everything except `kill -9`).
  - Supports human-readable `.log` (with embedded final report) or pure RFC-4180 `.csv` (`-o out.csv`).
- **Bilingual UI**: Auto-detects `LANG` for English / Simplified Chinese, or override with `-L cn` / `-L en`.

---

## Requirements

- **OS**: Linux (kernel with `fanotify` support; `tracefs`/`debugfs` recommended for full block-level attribution, with automatic `/proc/diskstats` + `/proc/<pid>/io` fallback)
- **Privileges**: `root` (`sudo`) required for `fanotify` and `tracefs`
- **Compiler**: `gcc` or `clang` with POSIX `pthread` (zero third-party libraries)

---

## Build & Install

```bash
gcc -O2 -Wall -Wextra -pthread iowatch.c -o iowatch
sudo install -m 0755 iowatch /usr/local/bin/iowatch
```

---

## Quick Start

```bash
# 1. Probe underlying physical disks, sibling partitions, swap, and mount options (no tracing)
sudo iowatch -t /volume1

# 2. Interactive monitoring (auto-logs to /tmp or /dev/shm; press Ctrl+C for full report)
sudo iowatch /volume1

# 3. 30-minute HDD spindown audit with a 120s idle threshold & 60s live checkpoints
sudo iowatch -e 30m -I 120 -S 60 /mnt/hdd

# 4. Overnight daemon run exporting clean RFC-4180 CSV + .summary.txt
sudo iowatch -D -e 8h -o /tmp/hdd_audit.csv /mnt/hdd

# 5. Trigger an instant live summary snapshot at any time without stopping capture
sudo kill -USR1 $(pidof iowatch)
```

---

## Command-Line Options

| Option | Description | Default |
| :--- | :--- | :--- |
| `-L, --lang <cn\|en>` | Output language (`cn` or `en`) | Auto from `LANG` |
| `-o, --output <file>` | Detailed log path (`.csv` for RFC-4180 CSV, else `.log`) | Auto in `/tmp` or `/dev/shm` |
| `--report <file>` | Custom summary report path | `<log_base>.summary.txt` |
| `--no-log` | Disable automatic off-disk log files (screen only) | Off |
| `-e, --duration <dur>` | Run duration (`30s`, `10m`, `1h`, `2d`) | Unlimited |
| `-s, --start <time>` | Scheduled start (`+30s`, `+10m`, `+2h`, or `YYYYMMDDHHMM`) | Immediate |
| `-r, --roll <interval>` | Rotate detailed log file (`30m`, `1h`, `1d`) | Off |
| `-D, --daemon` | Run in background daemon mode (graceful `SIGTERM` flushes report) | Off |
| `-i, --interval <sec>` | Coalesce burst events within N seconds (`0` = raw) | `1` |
| `--raw` | Alias for `-i 0` (disable live coalescing) | Off |
| `-S, --summary <sec>` | Live mini-summary & checkpoint interval (`0` = off) | `60` |
| `-I, --idle <sec>` | Quiet threshold in seconds before flagging `WAKEUP!` | `60` |
| `-R, --read` | Capture file paths for reads via `fanotify` (block reads always tracked) | Off |
| `-m, --min-bytes <N>` | Hide live events smaller than `N` bytes | `0` |
| `-p, --pid <PID>` | Filter live display to a specific PID | All |
| `-P, --process <name>` | Filter live display to process name substring | All |
| `-x, --exclude <p1,p2>` | Exclude comma-separated process names from live display | None |
| `--show-cache` | Show RAM page-cache hits in live stream | Hidden |
| `--show-probes` | Show sleep-safe probes (`hdparm -C` / `smartctl -n standby`) | Hidden |
| `-q, --quiet` | Suppress live stream (still prints final summary on exit) | Off |
| `--no-color` | Disable ANSI colors | Auto TTY |
| `--ascii` | Use ASCII borders instead of Unicode box-drawing characters | Unicode |
| `-t, --test` | Probe disk topology & static environment checks only | Off |
| `-d, --debug` | Print verbose debug diagnostics to `stderr` | Off |
| `-h, --help` | Show help message | — |

---

## Understanding Event Tags

| Tag | Meaning |
| :--- | :--- |
| `WRITE` | Physical disk write (`W`) or flush (`F`) |
| `READ` | Physical disk read (`R`) |
| `META` | Metadata / `atime` writeback |
| `SYNC` | Explicit barrier / cache flush request |
| `TRIM` | Block discard / TRIM (`D`) |
| `IOCTL` | Unprotected SMART/SCSI passthrough command without `-n standby` |
| `PROBE` | Sleep-safe `0 B` power/standby probe (hidden unless `--show-probes`) |
| `SWAP` | Swap I/O hitting a swap partition/file on the monitored disk |
| `SIBLING` | I/O from another partition on the same physical disk |
| `GHOST` | Physical block I/O with no corresponding file-layer event |
| `IDLE` | Monitored disks crossed the `-I` quiet threshold |
| `WAKEUP!` | First disk-waking physical I/O after an `IDLE` window |
