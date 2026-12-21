#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <limits.h>
#include <getopt.h>
#include <signal.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdbool.h>
#include <ctype.h>
#include <dirent.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/fanotify.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>

#ifndef O_LARGEFILE
#define O_LARGEFILE 0
#endif

#ifndef FAN_MARK_FILESYSTEM
#define FAN_MARK_FILESYSTEM 0x00000100
#endif

/* Linux kernel internal dev_t encoding (MINORBITS = 20) used by ftrace filters */
#define KERNEL_MKDEV(ma, mi) ((((uint32_t)(ma)) << 20) | ((uint32_t)(mi) & 0xFFFFFU))

#define VERSION "8.2.0"

/* ==================== 容量与常量配置 ==================== */
#define MAX_DISKS            64
#define MAX_DEVS             256
#define MAX_BDI_KEYS         64
#define MAX_PID_CACHE        2048
#define MAX_DIRTY_ENTRIES    2048
#define MAX_INODE_PATHS      2048
#define MAX_OFFENDERS        1024
#define MAX_PATHS            1024
#define MAX_WAKEUPS          512
#define MAX_COALESCE         256
#define MAX_CONTAINER_CACHE  256
#define MAX_EXCLUDES         64
#define FAN_RING_SIZE        4096
#define BLK_RING_SIZE        4096
#define WB_RING_SIZE         2048
#define FAN_BUF_SIZE         16384
#define MAX_RECURSE_DEPTH    16
#define DIRTY_WINDOW_SEC     40
#define ANALYZE_TICK_MS      200
#define COMM_LEN             32
#define SCOPE_LEN            96
#define CMDLINE_LEN          224
#define TRACK_PATH_LEN       512
#define SHORT_PATH_LEN       256

/* ==================== 枚举定义 ==================== */
typedef enum {
    FS_UNKNOWN = 0,
    FS_EXT4,
    FS_XFS,
    FS_ZFS,
    FS_BTRFS,
    FS_F2FS,
    FS_NTFS,
    FS_OTHER
} fs_type_t;

typedef enum {
    CAT_WRITE = 0,
    CAT_READ,
    CAT_META,
    CAT_SYNC,
    CAT_DISCARD,
    CAT_IOCTL,
    CAT_PROBE,
    CAT_SWAP,
    CAT_SIBLING,
    CAT_GHOST,
    CAT_CACHE
} event_cat_t;

/* ==================== 数据结构 ==================== */
typedef struct {
    char name[32];
    unsigned int maj;
    unsigned int min;
    int is_hdd;
    int diskstats_init;
    uint64_t last_r_sec;
    uint64_t last_w_sec;
    uint64_t last_r_ios;
    uint64_t last_w_ios;
    uint64_t total_r_bytes;
    uint64_t total_w_bytes;
    uint64_t total_r_ios;
    uint64_t total_w_ios;
    uint64_t win_r_bytes;
    uint64_t win_w_bytes;
} disk_info_t;

typedef struct {
    unsigned int maj;
    unsigned int min;
    char name[32];
    char phys_disk[32];
    int is_target_dev;       /* 1 = 监控挂载点自身设备或整盘, 0 = 同盘兄弟分区 */
    int is_whole_disk;       /* 1 = 整盘(如 sda), 0 = 分区(如 sda1) */
    int is_swap;             /* 1 = 活跃 Swap 分区 */
    char sibling_mount[256]; /* 兄弟分区挂载点或 [SWAP] */
} monitored_dev_t;

typedef struct {
    pid_t pid;
    pid_t ppid;
    unsigned long long starttime;
    char comm[COMM_LEN];
    char parent_comm[COMM_LEN];
    char cmdline[CMDLINE_LEN];
    char scope[SCOPE_LEN];
    int is_container;
    int is_kthread;
    uint64_t r_bytes_snap;
    uint64_t w_bytes_snap;
    time_t last_seen;
    char last_path[TRACK_PATH_LEN];
    time_t last_path_ts;
    int valid;
} proc_info_t;

typedef struct {
    char id[65];
    char name[64];
} container_cache_t;

typedef struct {
    ino_t inode;
    char path[TRACK_PATH_LEN];
    time_t ts;
    int valid;
} inode_path_t;

typedef struct {
    ino_t inode;
    dev_t dev;
    pid_t pid;
    pid_t ppid;
    char comm[COMM_LEN];
    char parent_comm[COMM_LEN];
    char cmdline[CMDLINE_LEN];
    char scope[SCOPE_LEN];
    int is_container;
    char path[TRACK_PATH_LEN];
    time_t dirty_ts;
    uint64_t dirty_bytes;
    uint32_t dirty_ops;
    int is_atime_only;
    int from_wb_trace;
    int active;
} dirty_entry_t;

typedef struct {
    struct timespec ts;
    pid_t pid;
    pid_t ppid;
    char comm[COMM_LEN];
    char parent_comm[COMM_LEN];
    char cmdline[CMDLINE_LEN];
    char scope[SCOPE_LEN];
    int is_container;
    int is_kthread;
    uint64_t mask;
    ino_t inode;
    dev_t dev;
    uint64_t io_w_delta;
    uint64_t io_r_delta;
    char path[TRACK_PATH_LEN];
} fan_event_t;

typedef struct {
    struct timespec ts;
    unsigned int maj;
    unsigned int min;
    char disk[32];
    char comm[COMM_LEN];
    char tail_comm[COMM_LEN];
    char cdb[48];
    pid_t pid;
    uint64_t sector;
    uint64_t bytes;
    int is_write;
    int is_read;
    int is_sync;
    int is_meta;
    int is_flush;
    int is_discard;
    int is_passthrough;
} blk_event_t;

typedef struct {
    struct timespec ts;
    char bdi[32];
    ino_t inode;
    pid_t pid;
    char comm[COMM_LEN];
    int is_atime;
    int is_sync_meta;
    int is_pages;
} wb_event_t;

typedef struct {
    char comm[COMM_LEN];
    char cmdline[CMDLINE_LEN];
    char scope[SCOPE_LEN];
    char parent_comm[COMM_LEN];
    pid_t last_pid;
    pid_t last_ppid;
    int is_container;
    int is_kthread;
    uint64_t pid_changes;
    uint64_t write_bytes;
    uint64_t read_bytes;
    uint64_t write_ops;
    uint64_t read_ops;
    uint64_t ioctl_bytes;
    uint64_t ioctl_ops;
    uint64_t probe_ops;
    uint64_t sync_ops;
    uint64_t meta_ops;
    uint64_t cache_hits;
    uint64_t attributed_bytes;
    uint64_t direct_bytes;
    uint64_t wakeups;
    /* 当前周期统计(用于实时阶段总结) */
    uint64_t win_write_bytes;
    uint64_t win_read_bytes;
    uint64_t win_ioctl_bytes;
    uint64_t win_ops;
    /* 周期性/节奏检测 */
    time_t first_seen;
    time_t last_seen;
    time_t last_burst_ts;
    uint64_t burst_count;
    double burst_gap_sum;
    double burst_gap_min;
    double burst_gap_max;
    /* Top 3 热点文件 */
    char top_paths[3][SHORT_PATH_LEN];
    uint64_t top_path_bytes[3];
    uint64_t top_path_ops[3];
    int valid;
} offender_t;

typedef struct {
    char path[TRACK_PATH_LEN];
    uint64_t write_bytes;
    uint64_t read_bytes;
    uint64_t write_ops;
    uint64_t read_ops;
    uint64_t win_bytes;
    char main_comm[COMM_LEN];
    char main_scope[SCOPE_LEN];
    time_t last_seen;
    int valid;
} path_stat_t;

typedef struct {
    struct timespec ts;
    time_t idle_sec;
    char disk[32];
    event_cat_t cat;
    uint64_t bytes;
    pid_t culprit_pid;
    char culprit_comm[COMM_LEN];
    char via_kthread[COMM_LEN];
    char scope[SCOPE_LEN];
    char path[SHORT_PATH_LEN];
    int confidence;
} wakeup_rec_t;

typedef struct {
    event_cat_t cat;
    char disk[32];
    pid_t pid;
    pid_t ppid;
    char comm[COMM_LEN];
    char parent_comm[COMM_LEN];
    char cmdline[CMDLINE_LEN];
    char via_kthread[COMM_LEN];
    char scope[SCOPE_LEN];
    char path[TRACK_PATH_LEN];
    int confidence;
    uint64_t bytes;
    uint64_t ops;
    uint32_t extra_files;
    int is_wakeup;
    time_t idle_before;
    struct timespec first_ts;
    struct timespec last_ts;
    int used;
} coalesce_bucket_t;

typedef struct {
    uint64_t phys_w_bytes;
    uint64_t phys_r_bytes;
    uint64_t phys_w_ops;
    uint64_t phys_r_ops;
    uint64_t ioctl_ops;
    uint64_t ioctl_bytes;
    uint64_t probe_ops;
    uint64_t sync_ops;
    uint64_t meta_ops;
    uint64_t atime_ops;
    uint64_t discard_ops;
    uint64_t cache_hits;
    uint64_t ghost_ops;
    uint64_t ghost_bytes;
    uint64_t sibling_ops;
    uint64_t sibling_bytes;
    uint64_t swap_ops;
    uint64_t swap_bytes;
    uint64_t jbd2_ops;
    uint64_t jbd2_bytes;
    uint64_t zfs_txg_commits;
    uint64_t total_wakeups;
    uint64_t dropped_fan;
    uint64_t dropped_blk;
    uint64_t dropped_wb;
    /* 空闲统计 */
    int is_idle;             /* 0 = ACTIVE, 1 = IDLE */
    time_t last_io_ts;
    time_t idle_enter_ts;
    time_t total_idle_sec;
    time_t longest_idle_sec;
    /* 当前阶段窗口统计 */
    uint64_t win_w_bytes;
    uint64_t win_r_bytes;
    uint64_t win_w_ops;
    uint64_t win_r_ops;
    uint64_t win_ioctl_bytes;
    uint64_t win_ioctl_ops;
    uint64_t win_probe_ops;
    uint64_t win_sync_ops;
    uint64_t win_wakeups;
    uint64_t win_ghost_ops;
    time_t win_start_ts;
} global_stats_t;

/* ==================== 全局配置与状态 ==================== */
static int g_is_cn = 0;
static int g_debug = 0;
static int g_quiet = 0;
static int g_daemon = 0;
static int g_monitor_read = 0;
static int g_show_cache = 0;
static int g_show_probes = 0; /* 默认自动过滤不唤醒硬盘的无害探测(hdparm -C / smartctl -n standby) */

/* 记录已确认携带 -n standby 的服务作用域，防止 2ms 短命 smartctl 退出过快读不到 cmdline */
static char g_safe_poller_scopes[32][SCOPE_LEN];
static int  g_safe_poller_cnt = 0;
static char g_safe_probe_sources[256] = {0};
static int g_test_mode = 0;
static int g_no_log = 0;
static int g_no_color = 0;
static int g_ascii_only = 0;
static int g_use_color = 0;
static int g_filter_pid = 0;
static char *g_filter_proc = NULL;
static char *g_user_log_path = NULL;
static char *g_user_report_path = NULL;
static char *g_start_str = NULL;
static char *g_duration_str = NULL;
static char *g_roll_str = NULL;
static int g_coalesce_sec = 1;
static int g_summary_interval = 60;
static int g_idle_threshold = 60;
static uint64_t g_min_bytes = 0;

static char g_excludes[MAX_EXCLUDES][COMM_LEN];
static int g_exclude_cnt = 0;

static pid_t g_self_pid = 0;
static volatile sig_atomic_t g_exit_flag = 0;
static volatile sig_atomic_t g_exit_sig = 0;
static volatile sig_atomic_t g_dump_flag = 0;
static int g_stop_pipe[2] = {-1, -1}; /* 专用于退出通知，永不清空，保持电平触发 */
static int g_main_pipe[2] = {-1, -1}; /* 专用于唤醒主线程(退出或 SIGUSR1) */
static int g_fan_fd = -1;
static int g_trace_fd = -1;
static int g_trace_enabled = 0;
static int g_wb_trace_enabled = 0;
static int g_trace_is_instance = 0;
static int g_trace_global_prev_enable = 0;
static char g_tracefs_root[256] = {0};
static char g_trace_dir[512] = {0};

static time_t g_start_ts = 0;
static time_t g_scheduled_start = 0;
static time_t g_run_duration = 0;
static time_t g_roll_interval = 0;
static time_t g_last_roll_ts = 0;
static time_t g_last_summary_ts = 0;

/* 环境探测结果 */
static char g_mnt_input[PATH_MAX] = {0};
static char g_mnt_real[PATH_MAX] = {0};
static char g_mnt_point[PATH_MAX] = {0};
static char g_mnt_source[PATH_MAX] = {0};
static char g_mnt_opts[512] = {0};
static char g_fs_name[64] = "unknown";
static fs_type_t g_fs_type = FS_UNKNOWN;
static dev_t g_mnt_dev = 0;
static int g_has_noatime = 0;
static int g_has_relatime = 0;
static int g_has_lazytime = 0;
static int g_ext4_commit = 5;
static int g_has_docker_dir = 0;
static int g_docker_safe_read = 0;
static int g_any_hdd = 0;
static int g_swap_on_disk = 0;
static char g_swap_devs[256] = {0};
static char g_zfs_pool[128] = {0};
static int g_zfs_txg_enabled = 0;
static uint64_t g_zfs_last_txg = 0;

static disk_info_t g_disks[MAX_DISKS];
static int g_disk_cnt = 0;
static char g_disk_list_str[512] = {0};

static monitored_dev_t g_devs[MAX_DEVS];
static int g_dev_cnt = 0;

static char g_bdi_keys[MAX_BDI_KEYS][32];
static int g_bdi_cnt = 0;

/* 日志输出句柄与路径 */
static FILE *g_detail_fp = NULL;
static int g_detail_is_csv = 0;
static char g_detail_path[PATH_MAX] = {0};
static char g_detail_base[PATH_MAX] = {0};
static char g_summary_path[PATH_MAX] = {0};
static char g_log_notice[256] = {0};

/* 锁体系：严禁嵌套加锁，彻底杜绝死锁 */
static pthread_mutex_t g_ring_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_ring_cnd = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_data_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_io_mtx   = PTHREAD_MUTEX_INITIALIZER;

/* 环形缓冲 */
static struct { fan_event_t buf[FAN_RING_SIZE]; int head, tail, count; } g_fan_ring;
static struct { blk_event_t buf[BLK_RING_SIZE]; int head, tail, count; } g_blk_ring;
static struct { wb_event_t  buf[WB_RING_SIZE];  int head, tail, count; } g_wb_ring;

/* 核心分析表 (由 g_data_mtx 保护) */
static proc_info_t       g_pids[MAX_PID_CACHE];
static int               g_pid_cnt = 0;
static container_cache_t g_ct_cache[MAX_CONTAINER_CACHE];
static int               g_ct_cnt = 0;
static inode_path_t      g_inode_paths[MAX_INODE_PATHS];
static int               g_inode_path_cursor = 0;
static dirty_entry_t     g_dirty[MAX_DIRTY_ENTRIES];
static int               g_dirty_cnt = 0;
static offender_t        g_offenders[MAX_OFFENDERS];
static int               g_offender_cnt = 0;
static path_stat_t       g_paths[MAX_PATHS];
static int               g_path_cnt = 0;
static wakeup_rec_t      g_wakeups[MAX_WAKEUPS];
static int               g_wakeup_cnt = 0;
static coalesce_bucket_t g_buckets[MAX_COALESCE];
static global_stats_t    g_stats;

static pthread_t g_fan_th, g_trace_th, g_analyzer_th;
static int g_fan_th_started = 0;
static int g_trace_th_started = 0;
static int g_analyzer_th_started = 0;

/* ==================== ANSI 色彩与基础工具 ==================== */
static const char *c_rst(void)  { return g_use_color ? "\033[0m"    : ""; }
static const char *c_bold(void) { return g_use_color ? "\033[1m"    : ""; }
static const char *c_dim(void)  { return g_use_color ? "\033[2m"    : ""; }
static const char *c_red(void)  { return g_use_color ? "\033[31m"   : ""; }
static const char *c_bred(void) { return g_use_color ? "\033[1;31m" : ""; }
static const char *c_grn(void)  { return g_use_color ? "\033[32m"   : ""; }
static const char *c_bgrn(void) { return g_use_color ? "\033[1;32m" : ""; }
static const char *c_yel(void)  { return g_use_color ? "\033[33m"   : ""; }
static const char *c_byel(void) { return g_use_color ? "\033[1;33m" : ""; }
static const char *c_cyn(void)  { return g_use_color ? "\033[36m"   : ""; }
static const char *c_bcyn(void) { return g_use_color ? "\033[1;36m" : ""; }
static const char *c_bmag(void) { return g_use_color ? "\033[1;35m" : ""; }

static void safe_copy(char *dst, const char *src, size_t sz) {
    if (!dst || sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t len = strnlen(src, sz - 1);
    if (len > 0) memmove(dst, src, len);
    dst[len] = '\0';
}

static void debug_log(const char *fmt, ...) {
    if (!g_debug) return;
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&g_io_mtx);
    fprintf(stderr, "[DEBUG] ");
    vfprintf(stderr, fmt, ap);
    fflush(stderr);
    pthread_mutex_unlock(&g_io_mtx);
    va_end(ap);
}

static int cmd_exists(const char *cmd) {
    char path[PATH_MAX];
    const char *dirs[] = {"/usr/sbin/", "/sbin/", "/usr/bin/", "/bin/", ""};
    for (int i = 0; i < 5; i++) {
        snprintf(path, sizeof(path), "%s%s", dirs[i], cmd);
        if (access(path, X_OK) == 0) return 1;
    }
    return 0;
}

static int write_sys_file(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0) fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    size_t len = strlen(val);
    ssize_t w = write(fd, val, len);
    int saved = errno;
    close(fd);
    if (w < 0) { errno = saved; return -1; }
    return 0;
}

static void format_bytes(uint64_t bytes, char *buf, size_t sz) {
    if (bytes < 1024ULL) {
        snprintf(buf, sz, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        snprintf(buf, sz, "%.1f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, sz, "%.2f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(buf, sz, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
}

static void format_duration(time_t sec, char *buf, size_t sz) {
    if (sec < 0) sec = 0;
    long d = (long)(sec / 86400);
    long h = (long)((sec % 86400) / 3600);
    long m = (long)((sec % 3600) / 60);
    long s = (long)(sec % 60);
    if (d > 0) snprintf(buf, sz, "%ldd %02ldh %02ldm", d, h, m);
    else if (h > 0) snprintf(buf, sz, "%ldh %02ldm %02lds", h, m, s);
    else if (m > 0) snprintf(buf, sz, "%ldm %02lds", m, s);
    else snprintf(buf, sz, "%lds", s);
}

static void format_cadence(const offender_t *o, char *buf, size_t sz) {
    if (!o || o->burst_count <= 1) {
        safe_copy(buf, g_is_cn ? "单次" : "once", sz);
        return;
    }
    double avg = o->burst_gap_sum / (double)(o->burst_count - 1);
    if (avg < 2.5) {
        safe_copy(buf, g_is_cn ? "持续" : "cont", sz);
    } else if (avg < 90.0) {
        snprintf(buf, sz, "~%.0fs", avg);
    } else if (avg < 5400.0) {
        snprintf(buf, sz, "~%.1fm", avg / 60.0);
    } else {
        snprintf(buf, sz, "~%.1fh", avg / 3600.0);
    }
}

static void render_bar(double pct, int width, int use_utf8, char *out, size_t sz) {
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    int filled = (int)((pct * width + 50.0) / 100.0);
    if (filled > width) filled = width;
    if (pct > 0.5 && filled == 0) filled = 1;
    out[0] = '\0';
    size_t pos = 0;
    const char *full_ch  = use_utf8 ? "█" : "#";
    const char *empty_ch = use_utf8 ? "░" : ".";
    for (int i = 0; i < width; i++) {
        const char *ch = (i < filled) ? full_ch : empty_ch;
        size_t cl = strlen(ch);
        if (pos + cl + 1 >= sz) break;
        memcpy(out + pos, ch, cl);
        pos += cl;
    }
    out[pos] = '\0';
}

static void shorten_path(const char *src, char *dst, size_t max_chars) {
    if (!src || !src[0]) { safe_copy(dst, "-", max_chars + 1); return; }
    size_t len = strlen(src);
    if (len <= max_chars || max_chars < 12) {
        safe_copy(dst, src, max_chars + 1);
        return;
    }
    size_t keep_head = max_chars / 3;
    size_t keep_tail = max_chars - keep_head - 3;
    snprintf(dst, max_chars + 1, "%.*s...%s", (int)keep_head, src, src + (len - keep_tail));
}

static void csv_write_field(FILE *f, const char *str) {
    if (!f) return;
    fputc('"', f);
    if (str) {
        for (const char *p = str; *p; p++) {
            if (*p == '"') fputs("\"\"", f);
            else if (*p == '\n' || *p == '\r') fputc(' ', f);
            else fputc(*p, f);
        }
    }
    fputc('"', f);
}

static const char *cat_tag(event_cat_t cat) {
    switch (cat) {
        case CAT_WRITE:   return "WRITE";
        case CAT_READ:    return "READ";
        case CAT_META:    return "META";
        case CAT_SYNC:    return "SYNC";
        case CAT_DISCARD: return "TRIM";
        case CAT_IOCTL:   return "IOCTL";
        case CAT_PROBE:   return "PROBE";
        case CAT_SWAP:    return "SWAP";
        case CAT_SIBLING: return "SIBLING";
        case CAT_GHOST:   return "GHOST";
        case CAT_CACHE:   return "CACHE";
        default:          return "IO";
    }
}

static const char *cat_color(event_cat_t cat) {
    switch (cat) {
        case CAT_WRITE:   return c_bmag();
        case CAT_READ:    return c_bcyn();
        case CAT_META:    return c_yel();
        case CAT_SYNC:    return c_byel();
        case CAT_DISCARD: return c_cyn();
        case CAT_IOCTL:   return c_yel();
        case CAT_PROBE:   return c_dim();
        case CAT_SWAP:    return c_bred();
        case CAT_SIBLING: return c_byel();
        case CAT_GHOST:   return c_red();
        case CAT_CACHE:   return c_dim();
        default:          return c_rst();
    }
}

static int is_generic_interpreter(const char *comm) {
    if (!comm || !comm[0]) return 0;
    return (strncmp(comm, "python", 6) == 0 ||
            strcmp(comm, "sh") == 0 || strcmp(comm, "bash") == 0 ||
            strcmp(comm, "dash") == 0 || strcmp(comm, "ash") == 0 ||
            strcmp(comm, "zsh") == 0 || strcmp(comm, "node") == 0 ||
            strcmp(comm, "java") == 0 || strncmp(comm, "php", 3) == 0 ||
            strcmp(comm, "perl") == 0 || strcmp(comm, "ruby") == 0 ||
            strcmp(comm, "busybox") == 0 || strcmp(comm, "dotnet") == 0);
}

static int is_cdb_always_sleep_safe(const char *cdb, uint64_t bytes) {
    if (bytes == 0) return 1;
    if (!cdb || !cdb[0]) return 0;
    unsigned int b[16];
    memset(b, 0, sizeof(b));
    int n = 0;
    const char *p = cdb;
    while (*p && n < 16) {
        while (*p == ' ') p++;
        if (!isxdigit((unsigned char)*p)) break;
        char *endp = NULL;
        unsigned long v = strtoul(p, &endp, 16);
        if (!endp || endp == p) break;
        b[n++] = (unsigned int)(v & 0xFFU);
        p = endp;
    }
    unsigned int ata_cmd = 0;
    if (n >= 15 && b[0] == 0x85) ata_cmd = b[14];
    else if (n >= 10 && b[0] == 0xA1) ata_cmd = b[9];
    if (ata_cmd == 0xE5 || ata_cmd == 0xE0 || ata_cmd == 0xE6 || ata_cmd == 0xE2) return 1;
    if (n >= 1 && b[0] == 0x00) return 1; /* SCSI TEST UNIT READY */
    return 0;
}

static void record_safe_probe_source_locked(const char *comm, const char *scope) {
    if (!comm || !comm[0]) return;
    char tag[144];
    if (scope && scope[0] && strcmp(scope, "Host") != 0)
        snprintf(tag, sizeof(tag), "%s[%s]", comm, scope);
    else
        safe_copy(tag, comm, sizeof(tag));

    if (strstr(g_safe_probe_sources, tag) == NULL) {
        if (g_safe_probe_sources[0]) {
            strncat(g_safe_probe_sources, ", ",
                    sizeof(g_safe_probe_sources) - strlen(g_safe_probe_sources) - 1);
        }
        strncat(g_safe_probe_sources, tag,
                sizeof(g_safe_probe_sources) - strlen(g_safe_probe_sources) - 1);
    }
}

static int is_passthrough_sleep_safe_locked(const char *comm, const char *cmdline,
                                            const char *scope, const char *cdb, uint64_t bytes) {
    /* 1. smartctl / smartd 携带 -n standby / -n sleep / -n idle / --nocheck=... (优先学习作用域) */
    if (comm && strstr(comm, "smart") != NULL) {
        if (cmdline && (strstr(cmdline, "-n standby") || strstr(cmdline, "-n sleep") ||
                        strstr(cmdline, "-n idle")    || strstr(cmdline, "-nstandby") ||
                        strstr(cmdline, "-nsleep")    || strstr(cmdline, "-nidle") ||
                        strstr(cmdline, "--nocheck=standby") || strstr(cmdline, "--nocheck=sleep") ||
                        strstr(cmdline, "--nocheck=idle"))) {
            if (scope && scope[0] && strcmp(scope, "Host") != 0) {
                int known = 0;
                for (int i = 0; i < g_safe_poller_cnt; i++) {
                    if (strcmp(g_safe_poller_scopes[i], scope) == 0) { known = 1; break; }
                }
                if (!known && g_safe_poller_cnt < 32) {
                    safe_copy(g_safe_poller_scopes[g_safe_poller_cnt++], scope, SCOPE_LEN);
                }
            }
            return 1;
        }
        /* 若极短进程退出过快没拿到完整参数，但该服务已被证实带 -n standby */
        if (scope && scope[0] && (!cmdline || strcmp(cmdline, comm) == 0)) {
            for (int i = 0; i < g_safe_poller_cnt; i++) {
                if (strcmp(g_safe_poller_scopes[i], scope) == 0) return 1;
            }
        }
    }

    /* 2. 0 字节或纯电源状态/休眠 CDB 永远不唤醒硬盘 */
    if (is_cdb_always_sleep_safe(cdb, bytes)) return 1;

    /* 3. hdparm 常规电源查询 (-C/-y/-Y) */
    if (comm && strcmp(comm, "hdparm") == 0) {
        if (!cmdline || !cmdline[0] || strstr(cmdline, " -C") ||
            strstr(cmdline, " -y") || strstr(cmdline, " -Y"))
            return 1;
    }

    return 0;
}

static void describe_passthrough_cdb(const char *cdb, const char *comm,
                                     uint64_t bytes, char *out, size_t sz) {
    unsigned int b[16];
    memset(b, 0, sizeof(b));
    int n = 0;
    if (cdb && cdb[0]) {
        const char *p = cdb;
        while (*p && n < 16) {
            while (*p == ' ') p++;
            if (!isxdigit((unsigned char)*p)) break;
            char *endp = NULL;
            unsigned long v = strtoul(p, &endp, 16);
            if (!endp || endp == p) break;
            b[n++] = (unsigned int)(v & 0xFFU);
            p = endp;
        }
    }

    /* SAT ATA PASS-THROUGH (16): 0x85, ATA command 在第 14 字节 (index 14)
     * SAT ATA PASS-THROUGH (12): 0xA1, ATA command 在第 9 字节  (index 9) */
    unsigned int ata_cmd = 0;
    if (n >= 15 && b[0] == 0x85) ata_cmd = b[14];
    else if (n >= 10 && b[0] == 0xA1) ata_cmd = b[9];

    if (ata_cmd == 0xE5) {
        safe_copy(out, g_is_cn ? "ATA 电源状态检测 (0xE5 CHECK POWER MODE, 不唤醒)"
                               : "ATA CHECK POWER MODE (0xE5, non-waking)", sz);
        return;
    } else if (ata_cmd == 0xB0) {
        safe_copy(out, g_is_cn ? "ATA SMART 寄存器读取 (0xB0, 频繁轮询可能影响休眠)"
                               : "ATA SMART read (0xB0, frequent polling may affect sleep)", sz);
        return;
    } else if (ata_cmd == 0xEC) {
        safe_copy(out, g_is_cn ? "ATA IDENTIFY 设备识别 (0xEC)"
                               : "ATA IDENTIFY DEVICE (0xEC)", sz);
        return;
    } else if (ata_cmd == 0xE0 || ata_cmd == 0xE6 || ata_cmd == 0xE2) {
        safe_copy(out, g_is_cn ? "ATA 休眠/待机指令 (STANDBY/SLEEP)"
                               : "ATA STANDBY/SLEEP command", sz);
        return;
    } else if (ata_cmd == 0x2F) {
        safe_copy(out, g_is_cn ? "ATA READ LOG EXT (0x2F 温度/日志读取)"
                               : "ATA READ LOG EXT (0x2F)", sz);
        return;
    } else if (n >= 1 && b[0] == 0x00) {
        safe_copy(out, g_is_cn ? "SCSI TEST UNIT READY (0 B 就绪探测)"
                               : "SCSI TEST UNIT READY (0 B probe)", sz);
        return;
    } else if (n >= 1 && b[0] == 0x12) {
        safe_copy(out, g_is_cn ? "SCSI INQUIRY 设备查询"
                               : "SCSI INQUIRY probe", sz);
        return;
    } else if (n >= 1 && b[0] == 0x4D) {
        safe_copy(out, g_is_cn ? "SCSI LOG SENSE (SMART/温度日志)"
                               : "SCSI LOG SENSE (SMART/temp)", sz);
        return;
    }

    if (bytes == 0) {
        if (comm && strcmp(comm, "hdparm") == 0) {
            safe_copy(out, g_is_cn ? "hdparm 电源/状态探测 (0 B, 非数据读写)"
                                   : "hdparm power/status probe (0 B, non-data)", sz);
        } else {
            safe_copy(out, g_is_cn ? "SCSI/ATA 控制探测指令 (0 B, 非扇区读写)"
                                   : "SCSI/ATA control probe (0 B, non-data)", sz);
        }
    } else if (comm && strstr(comm, "smart")) {
        safe_copy(out, g_is_cn ? "SMART 透传查询 (SG_IO, 非文件系统读写)"
                               : "SMART passthrough query (SG_IO, non-FS)", sz);
    } else {
        safe_copy(out, g_is_cn ? "SCSI/ATA 透传控制指令 (rwbs=N, 非数据扇区)"
                               : "SCSI/ATA passthrough cmd (rwbs=N, non-FS)", sz);
    }
}

static int is_excluded_comm(const char *comm) {
    if (!comm || !comm[0]) return 0;
    for (int i = 0; i < g_exclude_cnt; i++) {
        if (strcmp(g_excludes[i], comm) == 0) return 1;
    }
    return 0;
}

static int is_kthread_comm(const char *comm) {
    if (!comm || !comm[0]) return 1;
    if (strncmp(comm, "kworker", 7) == 0 ||
        strncmp(comm, "jbd2/", 5) == 0 ||
        strncmp(comm, "flush-", 6) == 0 ||
        strncmp(comm, "kswapd", 6) == 0 ||
        strncmp(comm, "xfsaild", 7) == 0 ||
        strncmp(comm, "xfs-", 4) == 0 ||
        strncmp(comm, "btrfs-", 6) == 0 ||
        strncmp(comm, "txg_sync", 8) == 0 ||
        strncmp(comm, "z_wr_", 5) == 0 ||
        strncmp(comm, "z_rd_", 5) == 0 ||
        strncmp(comm, "zio_", 4) == 0 ||
        strncmp(comm, "dmcrypt", 7) == 0 ||
        strncmp(comm, "kcryptd", 7) == 0 ||
        strncmp(comm, "kblockd", 7) == 0 ||
        strncmp(comm, "swapper", 7) == 0 ||
        strncmp(comm, "<idle>", 6) == 0 ||
        strncmp(comm, "ksoftirqd", 9) == 0 ||
        strncmp(comm, "kthreadd", 8) == 0 ||
        strstr(comm, "_raid") != NULL ||
        strstr(comm, "ext4-") != NULL) {
        return 1;
    }
    return 0;
}

static int is_log_daemon_comm(const char *comm) {
    if (!comm) return 0;
    return (strstr(comm, "rsyslog") != NULL ||
            strstr(comm, "syslog") != NULL ||
            strstr(comm, "journald") != NULL ||
            strstr(comm, "fluent") != NULL ||
            strstr(comm, "promtail") != NULL ||
            strstr(comm, "filebeat") != NULL ||
            strstr(comm, "vector") != NULL);
}

static int is_db_workload(const char *comm, const char *path) {
    if (comm) {
        if (strcasestr(comm, "sql") || strcasestr(comm, "postgres") ||
            strcasestr(comm, "maria") || strcasestr(comm, "mongo") ||
            strcasestr(comm, "redis") || strcasestr(comm, "influx") ||
            strcasestr(comm, "prometheus") || strcasestr(comm, "clickhouse"))
            return 1;
    }
    if (path) {
        if (strcasestr(path, ".db-wal") || strcasestr(path, ".db-journal") ||
            strcasestr(path, ".sqlite") || strcasestr(path, "/pg_wal/") ||
            strcasestr(path, "ib_logfile") || strcasestr(path, ".ldb"))
            return 1;
    }
    return 0;
}

/* ==================== 磁盘与文件系统拓扑发现 ==================== */
static void unescape_mount_path(const char *in, char *out, size_t sz) {
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < sz; i++) {
        if (in[i] == '\\' && in[i+1] >= '0' && in[i+1] <= '7' &&
            in[i+2] >= '0' && in[i+2] <= '7' &&
            in[i+3] >= '0' && in[i+3] <= '7') {
            int val = (in[i+1] - '0') * 64 + (in[i+2] - '0') * 8 + (in[i+3] - '0');
            out[j++] = (char)val;
            i += 3;
        } else {
            out[j++] = in[i];
        }
    }
    out[j] = '\0';
}

static int read_sys_dev_majmin(const char *dev_name, unsigned int *maj, unsigned int *min) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/sys/class/block/%s/dev", dev_name);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    int ok = (fscanf(f, "%u:%u", maj, min) == 2) ? 0 : -1;
    fclose(f);
    return ok;
}

static int is_partition_dev(const char *dev) {
    if (!dev || !dev[0]) return 0;
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/sys/class/block/%s/partition", dev);
    return access(p, F_OK) == 0;
}

static int is_physical_disk(const char *dev) {
    if (!dev || !dev[0]) return 0;
    if (is_partition_dev(dev)) return 0;
    if (strncmp(dev, "dm-", 3) == 0 || strncmp(dev, "loop", 4) == 0 ||
        strncmp(dev, "zram", 4) == 0 || strncmp(dev, "ram", 3) == 0 ||
        strncmp(dev, "bcache", 6) == 0 || strncmp(dev, "rbd", 3) == 0 ||
        strncmp(dev, "nbd", 3) == 0 || strncmp(dev, "drbd", 4) == 0)
        return 0;
    if (strncmp(dev, "md", 2) == 0 && isdigit((unsigned char)dev[2])) return 0;

    char p[PATH_MAX];
    snprintf(p, sizeof(p), "/sys/block/%s", dev);
    if (access(p, F_OK) != 0) return 0;

    if ((strncmp(dev, "sd", 2) == 0 && isalpha((unsigned char)dev[2])) ||
        (strncmp(dev, "vd", 2) == 0 && isalpha((unsigned char)dev[2])) ||
        (strncmp(dev, "hd", 2) == 0 && isalpha((unsigned char)dev[2])) ||
        (strncmp(dev, "xvd", 3) == 0 && isalpha((unsigned char)dev[3])) ||
        (strncmp(dev, "mmcblk", 6) == 0 && isdigit((unsigned char)dev[6])) ||
        (strncmp(dev, "nvme", 4) == 0 && isdigit((unsigned char)dev[4])) ||
        (strncmp(dev, "dasd", 4) == 0 && isalpha((unsigned char)dev[4])))
        return 1;
    return 0;
}

static void add_bdi_key(unsigned int maj, unsigned int min) {
    char key[32];
    snprintf(key, sizeof(key), "%u:%u", maj, min);
    for (int i = 0; i < g_bdi_cnt; i++) {
        if (strcmp(g_bdi_keys[i], key) == 0) return;
    }
    if (g_bdi_cnt < MAX_BDI_KEYS) {
        safe_copy(g_bdi_keys[g_bdi_cnt++], key, sizeof(g_bdi_keys[0]));
    }
}

static void add_monitored_dev(unsigned int maj, unsigned int min, const char *name,
                              const char *phys_disk, int is_target, int is_whole) {
    for (int i = 0; i < g_dev_cnt; i++) {
        if (g_devs[i].maj == maj && g_devs[i].min == min) {
            if (is_target) g_devs[i].is_target_dev = 1;
            return;
        }
    }
    if (g_dev_cnt >= MAX_DEVS) return;
    monitored_dev_t *d = &g_devs[g_dev_cnt++];
    memset(d, 0, sizeof(*d));
    d->maj = maj;
    d->min = min;
    safe_copy(d->name, name, sizeof(d->name));
    safe_copy(d->phys_disk, phys_disk, sizeof(d->phys_disk));
    d->is_target_dev = is_target;
    d->is_whole_disk = is_whole;
}

static void add_physical_disk(const char *disk, const char *target_part) {
    if (!disk || !disk[0] || !is_physical_disk(disk)) return;
    unsigned int dmaj = 0, dmin = 0;
    if (read_sys_dev_majmin(disk, &dmaj, &dmin) != 0) return;

    int found = 0;
    for (int i = 0; i < g_disk_cnt; i++) {
        if (strcmp(g_disks[i].name, disk) == 0) { found = 1; break; }
    }
    if (!found && g_disk_cnt < MAX_DISKS) {
        disk_info_t *di = &g_disks[g_disk_cnt++];
        memset(di, 0, sizeof(*di));
        safe_copy(di->name, disk, sizeof(di->name));
        di->maj = dmaj;
        di->min = dmin;

        char rot_path[PATH_MAX];
        snprintf(rot_path, sizeof(rot_path), "/sys/block/%s/queue/rotational", disk);
        FILE *rf = fopen(rot_path, "r");
        if (rf) {
            int rot = 0;
            if (fscanf(rf, "%d", &rot) == 1 && rot == 1) {
                di->is_hdd = 1;
                g_any_hdd = 1;
            }
            fclose(rf);
        }
        if (g_disk_list_str[0]) strncat(g_disk_list_str, ", ", sizeof(g_disk_list_str) - strlen(g_disk_list_str) - 1);
        strncat(g_disk_list_str, disk, sizeof(g_disk_list_str) - strlen(g_disk_list_str) - 1);
    }

    add_monitored_dev(dmaj, dmin, disk, disk, 1, 1);
    add_bdi_key(dmaj, dmin);

    /* 扫描该物理磁盘的所有分区，区分目标分区与同盘兄弟分区 */
    char blk_dir[PATH_MAX];
    snprintf(blk_dir, sizeof(blk_dir), "/sys/block/%s", disk);
    DIR *d = opendir(blk_dir);
    if (d) {
        struct dirent *en;
        size_t dlen = strlen(disk);
        while ((en = readdir(d)) != NULL) {
            if (strncmp(en->d_name, disk, dlen) != 0 || en->d_name[dlen] == '\0') continue;
            if (!is_partition_dev(en->d_name)) continue;
            unsigned int pmaj = 0, pmin = 0;
            if (read_sys_dev_majmin(en->d_name, &pmaj, &pmin) == 0) {
                int is_tgt = (target_part && strcmp(en->d_name, target_part) == 0) ? 1 : 0;
                add_monitored_dev(pmaj, pmin, en->d_name, disk, is_tgt, 0);
                if (is_tgt) add_bdi_key(pmaj, pmin);
            }
        }
        closedir(d);
    }
}

static void resolve_disk_recursive(const char *dev, const char *orig_part, int depth) {
    if (depth > MAX_RECURSE_DEPTH || !dev || !dev[0]) return;
    unsigned int maj = 0, min = 0;
    if (read_sys_dev_majmin(dev, &maj, &min) == 0) {
        add_bdi_key(maj, min);
    }

    char slaves_path[PATH_MAX];
    snprintf(slaves_path, sizeof(slaves_path), "/sys/class/block/%s/slaves", dev);
    DIR *d = opendir(slaves_path);
    if (d) {
        struct dirent *en;
        int has_slave = 0;
        while ((en = readdir(d)) != NULL) {
            if (en->d_name[0] == '.') continue;
            has_slave = 1;
            resolve_disk_recursive(en->d_name, is_partition_dev(en->d_name) ? en->d_name : orig_part, depth + 1);
        }
        closedir(d);
        if (has_slave) return;
    }

    if (is_partition_dev(dev)) {
        char parent_link[PATH_MAX];
        snprintf(parent_link, sizeof(parent_link), "/sys/class/block/%s/..", dev);
        char *real_p = realpath(parent_link, NULL);
        if (real_p) {
            char *slash = strrchr(real_p, '/');
            if (slash && slash[1]) {
                resolve_disk_recursive(slash + 1, dev, depth + 1);
            }
            free(real_p);
        }
        return;
    }

    if (is_physical_disk(dev)) {
        add_physical_disk(dev, orig_part);
    }
}

static int devpath_to_kernel_name(const char *dev_path, char *kname, size_t sz) {
    if (!dev_path || !dev_path[0]) return -1;
    struct stat st;
    if (stat(dev_path, &st) == 0 && S_ISBLK(st.st_mode)) {
        char sys_p[PATH_MAX];
        snprintf(sys_p, sizeof(sys_p), "/sys/dev/block/%u:%u",
                 (unsigned int)major(st.st_rdev), (unsigned int)minor(st.st_rdev));
        char *res = realpath(sys_p, NULL);
        if (res) {
            char *name = strrchr(res, '/');
            if (name && name[1]) {
                safe_copy(kname, name + 1, sz);
                free(res);
                return 0;
            }
            free(res);
        }
    }
    if (strncmp(dev_path, "/dev/", 5) == 0) {
        const char *name = strrchr(dev_path, '/');
        if (name && name[1]) {
            safe_copy(kname, name + 1, sz);
            return 0;
        }
    }
    return -1;
}

static void resolve_zfs_pool_disks(const char *pool) {
    if (!pool || !pool[0] || !cmd_exists("zpool")) return;
    /* 仅允许合法字符，防止命令注入 */
    for (const char *c = pool; *c; c++) {
        if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-' && *c != '.') return;
    }
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "zpool status -P '%s' 2>/dev/null", pool);
    FILE *fp = popen(cmd, "r");
    if (!fp) return;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char tok[PATH_MAX];
        if (sscanf(line, " %4095s", tok) == 1 && strncmp(tok, "/dev/", 5) == 0) {
            char kname[64] = {0};
            if (devpath_to_kernel_name(tok, kname, sizeof(kname)) == 0) {
                resolve_disk_recursive(kname, is_partition_dev(kname) ? kname : NULL, 0);
            }
        }
    }
    pclose(fp);
}

static void resolve_btrfs_extra_disks(const char *seed_kname) {
    if (!seed_kname || !seed_kname[0]) return;
    DIR *bd = opendir("/sys/fs/btrfs");
    if (!bd) return;
    struct dirent *en;
    while ((en = readdir(bd)) != NULL) {
        if (en->d_name[0] == '.') continue;
        char devdir[PATH_MAX];
        snprintf(devdir, sizeof(devdir), "/sys/fs/btrfs/%s/devices", en->d_name);
        char check[PATH_MAX + 128];
        snprintf(check, sizeof(check), "%s/%s", devdir, seed_kname);
        if (access(check, F_OK) == 0) {
            DIR *dd = opendir(devdir);
            if (dd) {
                struct dirent *de;
                while ((de = readdir(dd)) != NULL) {
                    if (de->d_name[0] == '.') continue;
                    resolve_disk_recursive(de->d_name, is_partition_dev(de->d_name) ? de->d_name : NULL, 0);
                }
                closedir(dd);
            }
            break;
        }
    }
    closedir(bd);
}

static void probe_sibling_mounts_and_swaps(void) {
    /* 1. 标注同盘兄弟分区的挂载点 */
    FILE *mf = fopen("/proc/self/mountinfo", "r");
    if (mf) {
        char line[8192];
        while (fgets(line, sizeof(line), mf)) {
            char *sep = strstr(line, " - ");
            if (!sep) continue;
            char f1[32], f2[32], f3[64], f4[PATH_MAX], f5[PATH_MAX];
            if (sscanf(line, "%31s %31s %63s %4095s %4095s", f1, f2, f3, f4, f5) != 5) continue;
            char fst[64], src[PATH_MAX];
            if (sscanf(sep + 3, "%63s %4095s", fst, src) != 2) continue;
            char mp[PATH_MAX];
            unescape_mount_path(f5, mp, sizeof(mp));
            if (strcmp(mp, g_mnt_point) == 0) continue;

            struct stat st;
            if (stat(src, &st) == 0 && S_ISBLK(st.st_mode)) {
                unsigned int ma = (unsigned int)major(st.st_rdev);
                unsigned int mi = (unsigned int)minor(st.st_rdev);
                for (int i = 0; i < g_dev_cnt; i++) {
                    if (g_devs[i].maj == ma && g_devs[i].min == mi && !g_devs[i].is_target_dev) {
                        if (!g_devs[i].sibling_mount[0]) {
                            safe_copy(g_devs[i].sibling_mount, mp, sizeof(g_devs[i].sibling_mount));
                        }
                    }
                }
            }
        }
        fclose(mf);
    }

    /* 1.5 为未直接挂载的兄弟分区探测 sysfs holders (例如 md0 / dm-0，纯内存不触盘) */
    for (int i = 0; i < g_dev_cnt; i++) {
        if (g_devs[i].is_target_dev || g_devs[i].is_whole_disk || g_devs[i].sibling_mount[0])
            continue;
        char hp[PATH_MAX];
        snprintf(hp, sizeof(hp), "/sys/class/block/%s/holders", g_devs[i].name);
        DIR *hd = opendir(hp);
        if (hd) {
            struct dirent *he;
            while ((he = readdir(hd)) != NULL) {
                if (he->d_name[0] == '.') continue;
                char tmp[64];
                snprintf(tmp, sizeof(tmp), "->%.48s", he->d_name);
                safe_copy(g_devs[i].sibling_mount, tmp, sizeof(g_devs[i].sibling_mount));
                break;
            }
            closedir(hd);
        }
    }

    /* 2. 检查 /proc/swaps 是否落在任何被监控物理磁盘上 */
    FILE *sf = fopen("/proc/swaps", "r");
    if (sf) {
        char line[512];
        int first = 1;
        while (fgets(line, sizeof(line), sf)) {
            if (first) { first = 0; continue; }
            char sdev[PATH_MAX], stype[64];
            if (sscanf(line, "%4095s %63s", sdev, stype) != 2) continue;
            struct stat st;
            if (stat(sdev, &st) != 0) continue;
            unsigned int ma = 0, mi = 0;
            char kname[64] = {0};
            if (S_ISBLK(st.st_mode)) {
                ma = (unsigned int)major(st.st_rdev);
                mi = (unsigned int)minor(st.st_rdev);
                devpath_to_kernel_name(sdev, kname, sizeof(kname));
            } else {
                /* swapfile: 检查其所在文件系统设备 */
                ma = (unsigned int)major(st.st_dev);
                mi = (unsigned int)minor(st.st_dev);
                if (st.st_dev == g_mnt_dev) {
                    g_swap_on_disk = 1;
                    if (g_swap_devs[0]) strncat(g_swap_devs, ", ", sizeof(g_swap_devs) - strlen(g_swap_devs) - 1);
                    strncat(g_swap_devs, sdev, sizeof(g_swap_devs) - strlen(g_swap_devs) - 1);
                }
                continue;
            }
            /* 检查 swap 设备本身或其物理底层盘是否在 g_devs / g_disks 中 */
            int matched = 0;
            for (int i = 0; i < g_dev_cnt; i++) {
                if (g_devs[i].maj == ma && g_devs[i].min == mi) {
                    g_devs[i].is_swap = 1;
                    if (!g_devs[i].sibling_mount[0]) safe_copy(g_devs[i].sibling_mount, "[SWAP]", sizeof(g_devs[i].sibling_mount));
                    matched = 1;
                    break;
                }
            }
            if (!matched && kname[0]) {
                /* 可能是 dm-swap 建在被监控磁盘之上: 检查 slaves */
                char slp[PATH_MAX];
                snprintf(slp, sizeof(slp), "/sys/class/block/%s/slaves", kname);
                DIR *sd = opendir(slp);
                if (sd) {
                    struct dirent *se;
                    while ((se = readdir(sd)) != NULL) {
                        if (se->d_name[0] == '.') continue;
                        for (int i = 0; i < g_disk_cnt; i++) {
                            if (strncmp(se->d_name, g_disks[i].name, strlen(g_disks[i].name)) == 0) {
                                matched = 1;
                                add_monitored_dev(ma, mi, kname, g_disks[i].name, 0, 0);
                                if (g_dev_cnt > 0) {
                                    g_devs[g_dev_cnt - 1].is_swap = 1;
                                    safe_copy(g_devs[g_dev_cnt - 1].sibling_mount, "[SWAP]", sizeof(g_devs[0].sibling_mount));
                                }
                                break;
                            }
                        }
                    }
                    closedir(sd);
                }
            }
            if (matched) {
                g_swap_on_disk = 1;
                const char *lbl = kname[0] ? kname : sdev;
                if (g_swap_devs[0]) strncat(g_swap_devs, ", ", sizeof(g_swap_devs) - strlen(g_swap_devs) - 1);
                strncat(g_swap_devs, lbl, sizeof(g_swap_devs) - strlen(g_swap_devs) - 1);
            }
        }
        fclose(sf);
    }
}

static int parse_mountinfo_for_path(const char *target_real) {
    FILE *mf = fopen("/proc/self/mountinfo", "r");
    if (!mf) return -1;

    char line[8192];
    size_t best_len = 0;
    int found = 0;
    char best_mp[PATH_MAX] = {0};
    char best_vfs_opts[512] = {0};
    char best_super_opts[512] = {0};
    char best_fs[64] = {0};
    char best_src[PATH_MAX] = {0};

    size_t tlen = strlen(target_real);
    while (fgets(line, sizeof(line), mf)) {
        char *sep = strstr(line, " - ");
        if (!sep) continue;

        char f1[32], f2[32], f3[64], f4[PATH_MAX], f5[PATH_MAX], f6[512];
        if (sscanf(line, "%31s %31s %63s %4095s %4095s %511s", f1, f2, f3, f4, f5, f6) != 6)
            continue;

        char mp[PATH_MAX];
        unescape_mount_path(f5, mp, sizeof(mp));
        size_t mplen = strlen(mp);
        while (mplen > 1 && mp[mplen - 1] == '/') mp[--mplen] = '\0';

        int match = 0;
        if (mplen == 1 && mp[0] == '/') {
            match = 1;
        } else if (tlen >= mplen && strncmp(target_real, mp, mplen) == 0 &&
                   (target_real[mplen] == '\0' || target_real[mplen] == '/')) {
            match = 1;
        }
        if (!match) continue;

        if (mplen >= best_len) {
            char fst[64] = {0}, src[PATH_MAX] = {0}, sopts[512] = {0};
            int n = sscanf(sep + 3, "%63s %4095s %511s", fst, src, sopts);
            if (n >= 2) {
                best_len = mplen;
                found = 1;
                safe_copy(best_mp, mp, sizeof(best_mp));
                safe_copy(best_vfs_opts, f6, sizeof(best_vfs_opts));
                safe_copy(best_super_opts, n >= 3 ? sopts : "", sizeof(best_super_opts));
                safe_copy(best_fs, fst, sizeof(best_fs));
                safe_copy(best_src, src, sizeof(best_src));
            }
        }
    }
    fclose(mf);

    if (!found) return -1;

    safe_copy(g_mnt_point, best_mp, sizeof(g_mnt_point));
    safe_copy(g_fs_name, best_fs, sizeof(g_fs_name));
    safe_copy(g_mnt_source, best_src, sizeof(g_mnt_source));

    /* 解析挂载参数 (兼顾 VFS 选项与 superblock 选项) */
    char combined[1024];
    snprintf(combined, sizeof(combined), "%s,%s", best_vfs_opts, best_super_opts);
    if (strstr(combined, "noatime"))  g_has_noatime = 1;
    if (strstr(combined, "relatime")) g_has_relatime = 1;
    if (strstr(combined, "lazytime")) g_has_lazytime = 1;

    char *cp = strstr(combined, "commit=");
    if (cp) {
        int cval = atoi(cp + 7);
        if (cval > 0) g_ext4_commit = cval;
    }

    /* 生成简洁展示用选项摘要 */
    snprintf(g_mnt_opts, sizeof(g_mnt_opts), "%s%s%s",
             g_has_noatime ? "noatime" : (g_has_relatime ? "relatime" : "atime"),
             g_has_lazytime ? ",lazytime" : "",
             "");
    if (strcmp(g_fs_name, "ext4") == 0 || strcmp(g_fs_name, "ext3") == 0) {
        char cbuf[32];
        snprintf(cbuf, sizeof(cbuf), ",commit=%d", g_ext4_commit);
        strncat(g_mnt_opts, cbuf, sizeof(g_mnt_opts) - strlen(g_mnt_opts) - 1);
    }

    if (strcmp(g_fs_name, "ext4") == 0 || strcmp(g_fs_name, "ext3") == 0 || strcmp(g_fs_name, "ext2") == 0)
        g_fs_type = FS_EXT4;
    else if (strcmp(g_fs_name, "xfs") == 0)
        g_fs_type = FS_XFS;
    else if (strcmp(g_fs_name, "zfs") == 0)
        g_fs_type = FS_ZFS;
    else if (strcmp(g_fs_name, "btrfs") == 0)
        g_fs_type = FS_BTRFS;
    else if (strcmp(g_fs_name, "f2fs") == 0)
        g_fs_type = FS_F2FS;
    else if (strstr(g_fs_name, "ntfs"))
        g_fs_type = FS_NTFS;
    else
        g_fs_type = FS_OTHER;

    return 0;
}

static int discover_environment(const char *mnt) {
    safe_copy(g_mnt_input, mnt, sizeof(g_mnt_input));
    if (!realpath(mnt, g_mnt_real)) {
        fprintf(stderr, "Error: cannot resolve path '%s': %s\n", mnt, strerror(errno));
        return -1;
    }
    struct stat st;
    if (stat(g_mnt_real, &st) != 0) {
        fprintf(stderr, "Error: cannot stat '%s': %s\n", g_mnt_real, strerror(errno));
        return -1;
    }
    g_mnt_dev = st.st_dev;
    add_bdi_key((unsigned int)major(g_mnt_dev), (unsigned int)minor(g_mnt_dev));

    if (parse_mountinfo_for_path(g_mnt_real) != 0) {
        fprintf(stderr, "Error: failed to find mountinfo entry for '%s'\n", g_mnt_real);
        return -1;
    }

    debug_log("Mount matched: point=%s fs=%s source=%s opts=%s dev=%u:%u\n",
              g_mnt_point, g_fs_name, g_mnt_source, g_mnt_opts,
              (unsigned int)major(g_mnt_dev), (unsigned int)minor(g_mnt_dev));

    /* 解析底层物理磁盘 */
    if (g_fs_type == FS_ZFS) {
        safe_copy(g_zfs_pool, g_mnt_source, sizeof(g_zfs_pool));
        char *slash = strchr(g_zfs_pool, '/');
        if (slash) *slash = '\0';
        resolve_zfs_pool_disks(g_zfs_pool);
        char txg_p[256];
        snprintf(txg_p, sizeof(txg_p), "/proc/spl/kstat/zfs/%s/txgs", g_zfs_pool);
        if (access(txg_p, R_OK) == 0) {
            g_zfs_txg_enabled = 1;
            debug_log("ZFS TXG telemetry enabled for pool '%s'\n", g_zfs_pool);
        }
    } else {
        char kname[64] = {0};
        if (devpath_to_kernel_name(g_mnt_source, kname, sizeof(kname)) == 0) {
            resolve_disk_recursive(kname, is_partition_dev(kname) ? kname : NULL, 0);
            if (g_fs_type == FS_BTRFS) {
                resolve_btrfs_extra_disks(kname);
            }
        }
    }

    /* 兜底尝试 findmnt (处理特殊设备名) */
    if (g_disk_cnt == 0 && cmd_exists("findmnt")) {
        char cmd[PATH_MAX + 64];
        snprintf(cmd, sizeof(cmd), "findmnt -n -o SOURCE --target '%s' 2>/dev/null", g_mnt_point);
        FILE *fp = popen(cmd, "r");
        if (fp) {
            char src[PATH_MAX] = {0};
            if (fgets(src, sizeof(src), fp)) {
                src[strcspn(src, "\r\n")] = '\0';
                char *brk = strchr(src, '['); /* 去除 btrfs subvol 后缀 /dev/sda1[/@] */
                if (brk) *brk = '\0';
                char kname[64] = {0};
                if (devpath_to_kernel_name(src, kname, sizeof(kname)) == 0) {
                    resolve_disk_recursive(kname, is_partition_dev(kname) ? kname : NULL, 0);
                }
            }
            pclose(fp);
        }
    }

    probe_sibling_mounts_and_swaps();

    /* 纯内存检测 Docker (绝不对被监控挂载点做 access/stat 子路径探测，确保零唤醒!) */
    FILE *dmf = fopen("/proc/self/mountinfo", "r");
    if (dmf) {
        char line[4096];
        while (fgets(line, sizeof(line), dmf)) {
            if (strstr(line, " - overlay ") && strstr(line, g_mnt_point)) {
                g_has_docker_dir = 1;
                break;
            }
        }
        fclose(dmf);
    }
    struct stat dst;
    if (stat("/var/lib/docker", &dst) == 0) {
        if (dst.st_dev == g_mnt_dev) {
            g_has_docker_dir = 1;
            g_docker_safe_read = 0; /* 避免读取导致自身触发磁盘IO */
        } else {
            g_docker_safe_read = 1;
        }
    }
    return 0;
}

static monitored_dev_t *lookup_monitored_dev(unsigned int maj, unsigned int min) {
    for (int i = 0; i < g_dev_cnt; i++) {
        if (g_devs[i].maj == maj && g_devs[i].min == min) return &g_devs[i];
    }
    return NULL;
}

static int is_path_on_monitored_disk(const char *path) {
    if (!path || !path[0]) return 0;
    struct stat st;
    char probe[PATH_MAX];
    safe_copy(probe, path, sizeof(probe));
    if (stat(probe, &st) != 0) {
        char *slash = strrchr(probe, '/');
        if (slash) {
            if (slash == probe) probe[1] = '\0';
            else *slash = '\0';
        } else {
            safe_copy(probe, ".", sizeof(probe));
        }
        if (stat(probe, &st) != 0) return 0;
    }
    if (st.st_dev == g_mnt_dev) return 1;
    /* 检查该路径所在文件系统是否也落在被监控的物理盘上(同盘兄弟分区) */
    unsigned int ma = (unsigned int)major(st.st_dev);
    unsigned int mi = (unsigned int)minor(st.st_dev);
    if (lookup_monitored_dev(ma, mi) != NULL) return 1;

    /* 若 st_dev 是匿名/dm/btrfs，通过 mountinfo 查它的源块设备 */
    char resolved[PATH_MAX];
    if (realpath(probe, resolved)) {
        FILE *mf = fopen("/proc/self/mountinfo", "r");
        if (mf) {
            char line[8192], best_src[PATH_MAX] = {0};
            size_t best_len = 0, rlen = strlen(resolved);
            while (fgets(line, sizeof(line), mf)) {
                char *sep = strstr(line, " - ");
                if (!sep) continue;
                char f1[32], f2[32], f3[64], f4[PATH_MAX], f5[PATH_MAX];
                if (sscanf(line, "%31s %31s %63s %4095s %4095s", f1, f2, f3, f4, f5) != 5) continue;
                char mp[PATH_MAX];
                unescape_mount_path(f5, mp, sizeof(mp));
                size_t mplen = strlen(mp);
                while (mplen > 1 && mp[mplen - 1] == '/') mp[--mplen] = '\0';
                int match = (mplen == 1 && mp[0] == '/') ||
                            (rlen >= mplen && strncmp(resolved, mp, mplen) == 0 &&
                             (resolved[mplen] == '\0' || resolved[mplen] == '/'));
                if (match && mplen >= best_len) {
                    char fst[64], src[PATH_MAX];
                    if (sscanf(sep + 3, "%63s %4095s", fst, src) == 2) {
                        if (strcmp(fst, "tmpfs") == 0 || strcmp(fst, "ramfs") == 0) {
                            best_len = mplen;
                            safe_copy(best_src, "tmpfs", sizeof(best_src));
                        } else {
                            best_len = mplen;
                            safe_copy(best_src, src, sizeof(best_src));
                        }
                    }
                }
            }
            fclose(mf);
            if (strcmp(best_src, "tmpfs") == 0) return 0;
            struct stat bst;
            if (best_src[0] && stat(best_src, &bst) == 0 && S_ISBLK(bst.st_mode)) {
                if (lookup_monitored_dev((unsigned int)major(bst.st_rdev),
                                         (unsigned int)minor(bst.st_rdev)) != NULL)
                    return 1;
            }
        }
    }
    return 0;
}

/* ==================== 进程 / 容器 / Systemd 服务解析 ==================== */
static void resolve_docker_name_locked(const char *full_id, char *out, size_t sz) {
    if (!full_id || strlen(full_id) < 12) { safe_copy(out, "ct:unknown", sz); return; }
    for (int i = 0; i < g_ct_cnt; i++) {
        if (strcmp(g_ct_cache[i].id, full_id) == 0) {
            snprintf(out, sz, "ct:%s", g_ct_cache[i].name);
            return;
        }
    }
    char cname[64] = {0};
    if (g_docker_safe_read && strlen(full_id) >= 32) {
        char cfg[PATH_MAX];
        snprintf(cfg, sizeof(cfg), "/var/lib/docker/containers/%s/config.v2.json", full_id);
        FILE *f = fopen(cfg, "r");
        if (f) {
            char buf[8192];
            size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            buf[n] = '\0';
            fclose(f);
            char *np = strstr(buf, "\"Name\":\"");
            if (np) {
                np += 8;
                if (*np == '/') np++;
                size_t k = 0;
                while (*np && *np != '"' && k + 1 < sizeof(cname)) cname[k++] = *np++;
                cname[k] = '\0';
            }
        }
    }
    if (!cname[0]) {
        snprintf(cname, sizeof(cname), "%.12s", full_id);
    }
    if (g_ct_cnt < MAX_CONTAINER_CACHE) {
        safe_copy(g_ct_cache[g_ct_cnt].id, full_id, sizeof(g_ct_cache[0].id));
        safe_copy(g_ct_cache[g_ct_cnt].name, cname, sizeof(g_ct_cache[0].name));
        g_ct_cnt++;
    }
    snprintf(out, sz, "ct:%s", cname);
}

static void parse_proc_scope_locked(pid_t pid, char *scope, size_t sz, int *is_container) {
    *is_container = 0;
    safe_copy(scope, "Host", sz);

    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cgroup", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[512];
    char svc_fallback[SCOPE_LEN] = {0};
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        /* Docker / containerd / cri-containerd / podman */
        const char *prefixes[] = {"docker-", "cri-containerd-", "containerd-", "libpod-", "/docker/"};
        for (int k = 0; k < 5; k++) {
            char *p = strstr(line, prefixes[k]);
            if (p) {
                p += strlen(prefixes[k]);
                char id[65] = {0};
                size_t n = 0;
                while (isxdigit((unsigned char)p[n]) && n < 64) { id[n] = p[n]; n++; }
                id[n] = '\0';
                if (n >= 12) {
                    *is_container = 1;
                    if (k == 0 || k == 4) {
                        resolve_docker_name_locked(id, scope, sz);
                    } else if (k == 3) {
                        snprintf(scope, sz, "podman:%.12s", id);
                    } else {
                        snprintf(scope, sz, "ct:%.12s", id);
                    }
                    fclose(f);
                    return;
                }
            }
        }
        /* LXC / Proxmox CT */
        char *lxc = strstr(line, "/lxc/");
        if (!lxc) lxc = strstr(line, "lxc.payload.");
        if (lxc) {
            lxc += (lxc[0] == '/') ? 5 : 12;
            char ctid[48] = {0};
            size_t n = 0;
            while (lxc[n] && lxc[n] != '/' && lxc[n] != '.' && n + 1 < sizeof(ctid)) {
                ctid[n] = lxc[n]; n++;
            }
            ctid[n] = '\0';
            if (ctid[0]) {
                *is_container = 1;
                snprintf(scope, sz, "lxc:%s", ctid);
                fclose(f);
                return;
            }
        }
        /* Systemd 服务单元提取 (仅作宿主机服务标识) */
        if (!svc_fallback[0]) {
            char *svc = strstr(line, ".service");
            if (svc) {
                char *start = svc;
                while (start > line && *start != '/') start--;
                if (*start == '/') start++;
                size_t slen = (size_t)(svc - start);
                if (slen > 0 && slen < 64 && strncmp(start, "user@", 5) != 0) {
                    snprintf(svc_fallback, sizeof(svc_fallback), "svc:%.*s", (int)slen, start);
                }
            }
        }
    }
    fclose(f);
    if (svc_fallback[0]) safe_copy(scope, svc_fallback, sz);
}

static unsigned long long read_proc_starttime(pid_t pid, pid_t *out_ppid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    char *rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ') return 0;
    /* rp+2 开始为字段 3 (state), 字段 4 为 ppid, 字段 22 为 starttime */
    char *p = rp + 2;
    int field = 3;
    unsigned long long stime = 0;
    while (*p && field <= 22) {
        while (*p == ' ') p++;
        if (field == 4 && out_ppid) *out_ppid = (pid_t)strtol(p, NULL, 10);
        if (field == 22) { stime = strtoull(p, NULL, 10); break; }
        while (*p && *p != ' ') p++;
        field++;
    }
    return stime;
}

static void read_proc_cmdline(pid_t pid, const char *comm, char *out, size_t sz) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0) { safe_copy(out, comm, sz); return; }
    char raw[512];
    ssize_t n = read(fd, raw, sizeof(raw) - 1);
    close(fd);
    if (n <= 0) { safe_copy(out, comm, sz); return; }
    raw[n] = '\0';

    /* 拼接简洁的 cmdline (将 \0 转为空格，压缩路径) */
    char clean[CMDLINE_LEN] = {0};
    size_t out_pos = 0;
    int arg_idx = 0;
    ssize_t i = 0;
    while (i < n && out_pos + 2 < sizeof(clean) && arg_idx < 10) {
        const char *arg = raw + i;
        size_t alen = strlen(arg);
        if (alen > 0) {
            const char *tok = arg;
            if (arg_idx == 0) {
                const char *sl = strrchr(arg, '/');
                if (sl && sl[1]) tok = sl + 1;
            }
            if (out_pos > 0) clean[out_pos++] = ' ';
            size_t tlen = strlen(tok);
            size_t avail = sizeof(clean) - 1 - out_pos;
            if (tlen > avail) tlen = avail;
            memcpy(clean + out_pos, tok, tlen);
            out_pos += tlen;
            arg_idx++;
        }
        i += (ssize_t)alen + 1;
    }
    clean[out_pos] = '\0';
    safe_copy(out, clean[0] ? clean : comm, sz);
}

static int read_proc_io_bytes(pid_t pid, uint64_t *r_bytes, uint64_t *w_bytes) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/io", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[128];
    unsigned long long rb = 0, wb = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "read_bytes:", 11) == 0) {
            sscanf(line + 11, "%llu", &rb);
        } else if (strncmp(line, "write_bytes:", 12) == 0) {
            sscanf(line + 12, "%llu", &wb);
        }
    }
    fclose(f);
    if (r_bytes) *r_bytes = (uint64_t)rb;
    if (w_bytes) *w_bytes = (uint64_t)wb;
    return 0;
}

static void read_comm_fast(pid_t pid, char *out, size_t sz) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        char buf[64] = {0};
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            buf[strcspn(buf, "\r\n")] = '\0';
            safe_copy(out, buf, sz);
            return;
        }
    }
    safe_copy(out, "?", sz);
}

/* 必须在 g_data_mtx 锁内调用，绝不重入锁 */
static proc_info_t *get_or_update_proc_locked(pid_t pid, const char *hint_comm,
                                              uint64_t *out_r_delta, uint64_t *out_w_delta) {
    if (out_r_delta) *out_r_delta = 0;
    if (out_w_delta) *out_w_delta = 0;
    if (pid <= 0) return NULL;

    time_t now = time(NULL);
    pid_t ppid = -1;
    unsigned long long stime = read_proc_starttime(pid, &ppid);

    int slot = -1;
    int oldest = 0;
    for (int i = 0; i < g_pid_cnt; i++) {
        if (g_pids[i].valid && g_pids[i].pid == pid) {
            slot = i;
            break;
        }
        if (g_pids[i].last_seen < g_pids[oldest].last_seen) oldest = i;
    }

    int need_refresh = 0;
    if (slot == -1) {
        slot = (g_pid_cnt < MAX_PID_CACHE) ? g_pid_cnt++ : oldest;
        need_refresh = 1;
    } else if (stime != 0 && g_pids[slot].starttime != 0 && g_pids[slot].starttime != stime) {
        /* 检测到 PID 复用! 立即重置条目 */
        need_refresh = 1;
    }

    proc_info_t *p = &g_pids[slot];
    if (need_refresh) {
        memset(p, 0, sizeof(*p));
        p->pid = pid;
        p->ppid = ppid;
        p->starttime = stime;
        p->valid = 1;
        read_comm_fast(pid, p->comm, sizeof(p->comm));
        if (strcmp(p->comm, "?") == 0 && hint_comm && hint_comm[0]) {
            safe_copy(p->comm, hint_comm, sizeof(p->comm));
        }
        if (p->ppid > 0) read_comm_fast(p->ppid, p->parent_comm, sizeof(p->parent_comm));
        else safe_copy(p->parent_comm, "?", sizeof(p->parent_comm));

        p->is_kthread = (pid == 2 || p->ppid == 2 || is_kthread_comm(p->comm)) ? 1 : 0;
        if (p->is_kthread) {
            safe_copy(p->cmdline, p->comm, sizeof(p->cmdline));
            safe_copy(p->scope, "Kernel", sizeof(p->scope));
            p->is_container = 0;
        } else {
            read_proc_cmdline(pid, p->comm, p->cmdline, sizeof(p->cmdline));
            parse_proc_scope_locked(pid, p->scope, sizeof(p->scope), &p->is_container);
        }
        uint64_t rb = 0, wb = 0;
        if (read_proc_io_bytes(pid, &rb, &wb) == 0) {
            p->r_bytes_snap = rb;
            p->w_bytes_snap = wb;
        }
    } else {
        /* 仅刷新 /proc/<pid>/io 增量 */
        uint64_t rb = 0, wb = 0;
        if (read_proc_io_bytes(pid, &rb, &wb) == 0) {
            if (rb > p->r_bytes_snap) {
                if (out_r_delta) *out_r_delta = rb - p->r_bytes_snap;
                p->r_bytes_snap = rb;
            }
            if (wb > p->w_bytes_snap) {
                if (out_w_delta) *out_w_delta = wb - p->w_bytes_snap;
                p->w_bytes_snap = wb;
            }
        }
        if (strcmp(p->comm, "?") == 0 && hint_comm && hint_comm[0]) {
            safe_copy(p->comm, hint_comm, sizeof(p->comm));
        }
    }
    p->last_seen = now;
    return p;
}

/* ==================== 前向声明 (在输出模块中实现) ==================== */
static void emit_realtime_bucket(const coalesce_bucket_t *b);
static void emit_idle_transition(int entering_idle, time_t idle_sec);

/* ==================== Inode / 脏数据追踪与归因引擎 ==================== */
static void record_inode_path_locked(ino_t ino, const char *path) {
    if (ino == 0 || !path || !path[0]) return;
    time_t now = time(NULL);
    for (int i = 0; i < MAX_INODE_PATHS; i++) {
        if (g_inode_paths[i].valid && g_inode_paths[i].inode == ino) {
            safe_copy(g_inode_paths[i].path, path, sizeof(g_inode_paths[i].path));
            g_inode_paths[i].ts = now;
            return;
        }
    }
    int idx = g_inode_path_cursor % MAX_INODE_PATHS;
    g_inode_path_cursor++;
    g_inode_paths[idx].inode = ino;
    safe_copy(g_inode_paths[idx].path, path, sizeof(g_inode_paths[idx].path));
    g_inode_paths[idx].ts = now;
    g_inode_paths[idx].valid = 1;
}

static const char *lookup_inode_path_locked(ino_t ino) {
    if (ino == 0) return NULL;
    for (int i = 0; i < MAX_INODE_PATHS; i++) {
        if (g_inode_paths[i].valid && g_inode_paths[i].inode == ino) {
            return g_inode_paths[i].path;
        }
    }
    return NULL;
}

static void record_dirty_locked(ino_t ino, dev_t dev, pid_t pid, pid_t ppid,
                                const char *comm, const char *parent_comm,
                                const char *cmdline, const char *scope, int is_container,
                                const char *path, uint64_t bytes_delta,
                                int is_atime_only, int from_wb_trace) {
    if (pid <= 0 || is_kthread_comm(comm)) return;
    time_t now = time(NULL);
    int slot = -1;
    int oldest = 0;

    for (int i = 0; i < g_dirty_cnt; i++) {
        if (g_dirty[i].active && now - g_dirty[i].dirty_ts > DIRTY_WINDOW_SEC * 2) {
            g_dirty[i].active = 0;
        }
        if (g_dirty[i].active && g_dirty[i].pid == pid &&
            (ino == 0 || g_dirty[i].inode == ino || g_dirty[i].inode == 0)) {
            slot = i;
            break;
        }
        if (!g_dirty[i].active && slot == -1) slot = i;
        if (g_dirty[i].dirty_ts < g_dirty[oldest].dirty_ts) oldest = i;
    }

    if (slot == -1) {
        slot = (g_dirty_cnt < MAX_DIRTY_ENTRIES) ? g_dirty_cnt++ : oldest;
        memset(&g_dirty[slot], 0, sizeof(dirty_entry_t));
    } else if (!g_dirty[slot].active) {
        memset(&g_dirty[slot], 0, sizeof(dirty_entry_t));
    }

    dirty_entry_t *d = &g_dirty[slot];
    if (ino != 0) d->inode = ino;
    if (dev != 0) d->dev = dev;
    d->pid = pid;
    d->ppid = ppid;
    safe_copy(d->comm, comm, sizeof(d->comm));
    safe_copy(d->parent_comm, parent_comm ? parent_comm : "?", sizeof(d->parent_comm));
    safe_copy(d->cmdline, (cmdline && cmdline[0]) ? cmdline : comm, sizeof(d->cmdline));
    safe_copy(d->scope, (scope && scope[0]) ? scope : "Host", sizeof(d->scope));
    d->is_container = is_container;
    if (path && path[0]) {
        safe_copy(d->path, path, sizeof(d->path));
    } else if (!d->path[0] && ino != 0) {
        const char *known = lookup_inode_path_locked(ino);
        if (known) safe_copy(d->path, known, sizeof(d->path));
    }
    d->dirty_ts = now;
    d->dirty_bytes += bytes_delta;
    d->dirty_ops++;
    if (is_atime_only && d->dirty_ops == 1) d->is_atime_only = 1;
    else if (!is_atime_only) d->is_atime_only = 0;
    if (from_wb_trace) d->from_wb_trace = 1;
    d->active = 1;
}

/* 修复原版 best_owner 恒为 -1 的数学错误，采用多维加权打分 */
static dirty_entry_t *find_best_dirty_culprit_locked(time_t now, int is_meta, int *out_conf) {
    if (out_conf) *out_conf = 0;
    dirty_entry_t *best = NULL;
    int best_score = 0;
    int recent_distinct_pids = 0;
    pid_t seen_pids[8];
    int seen_cnt = 0;

    for (int i = 0; i < g_dirty_cnt; i++) {
        dirty_entry_t *d = &g_dirty[i];
        if (!d->active) continue;
        long age = (long)(now - d->dirty_ts);
        if (age > DIRTY_WINDOW_SEC) {
            d->active = 0;
            continue;
        }
        if (age < 0) age = 0;

        if (age <= 6) {
            int dup = 0;
            for (int k = 0; k < seen_cnt; k++) {
                if (seen_pids[k] == d->pid) { dup = 1; break; }
            }
            if (!dup) {
                if (seen_cnt < 8) seen_pids[seen_cnt++] = d->pid;
                recent_distinct_pids++;
            }
        }

        int score = 0;
        if (age <= 2)       score += 56;
        else if (age <= 6)  score += 48; /* 覆盖 ext4/zfs 默认 5s commit */
        else if (age <= 15) score += 36;
        else if (age <= 32) score += 24; /* 覆盖 Linux 默认 30s dirty_expire */
        else                score += 14;

        if (d->dirty_bytes > 0)                  score += 20;
        if (d->dirty_bytes >= 64ULL * 1024ULL)   score += 8;
        if (d->dirty_bytes >= 1024ULL * 1024ULL) score += 8;
        if (d->dirty_ops >= 3)                   score += 6;
        if (d->from_wb_trace)                    score += 10;
        if (is_meta && d->is_atime_only)         score += 10;

        if (score > best_score) {
            best_score = score;
            best = d;
        }
    }

    if (!best) return NULL;
    /* 若同一短暂窗口内存在多个并发写进程，适度下调置信度以保持诚实 */
    if (recent_distinct_pids >= 3) best_score -= 15;
    else if (recent_distinct_pids == 2) best_score -= 8;

    if (best_score < 20) best_score = 20;
    if (best_score > 98) best_score = 98;
    if (out_conf) *out_conf = best_score;
    return best;
}

/* ==================== 嫌疑进程、热点路径与唤醒记录 ==================== */
static void update_offender_top_path_locked(offender_t *o, const char *path, uint64_t bytes) {
    if (!o || !path || !path[0] || strcmp(path, "-") == 0) return;
    char short_p[SHORT_PATH_LEN];
    safe_copy(short_p, path, sizeof(short_p));

    for (int i = 0; i < 3; i++) {
        if (o->top_paths[i][0] && strcmp(o->top_paths[i], short_p) == 0) {
            o->top_path_bytes[i] += bytes;
            o->top_path_ops[i]++;
            return;
        }
    }
    int min_idx = 0;
    for (int i = 0; i < 3; i++) {
        if (!o->top_paths[i][0]) { min_idx = i; break; }
        if (o->top_path_bytes[i] < o->top_path_bytes[min_idx] ||
            (o->top_path_bytes[i] == o->top_path_bytes[min_idx] &&
             o->top_path_ops[i] < o->top_path_ops[min_idx])) {
            min_idx = i;
        }
    }
    if (!o->top_paths[min_idx][0] || bytes > o->top_path_bytes[min_idx] || o->top_path_ops[min_idx] <= 1) {
        safe_copy(o->top_paths[min_idx], short_p, sizeof(o->top_paths[min_idx]));
        o->top_path_bytes[min_idx] = bytes;
        o->top_path_ops[min_idx] = 1;
    }
}

static offender_t *get_or_create_offender_locked(const char *comm, const char *cmdline,
                                                 const char *scope, const char *parent_comm,
                                                 pid_t pid, pid_t ppid,
                                                 int is_container, int is_kthread) {
    const char *c = (comm && comm[0]) ? comm : "unknown";
    const char *s = (scope && scope[0]) ? scope : "Host";
    const char *cmd = (cmdline && cmdline[0]) ? cmdline : c;

    int split_by_cmd = is_generic_interpreter(c);
    for (int i = 0; i < g_offender_cnt; i++) {
        offender_t *o = &g_offenders[i];
        if (!o->valid) continue;
        if (strcmp(o->comm, c) == 0 && strcmp(o->scope, s) == 0) {
            /* 仅对通用解释器(python/bash/node/java等)按 cmdline 拆分，常规二进制按 (comm, scope) 聚合 */
            if (!split_by_cmd || strcmp(o->cmdline, cmd) == 0 || g_offender_cnt > MAX_OFFENDERS - 128) {
                if (pid > 0 && o->last_pid != pid) {
                    o->last_pid = pid;
                    o->pid_changes++;
                }
                if (ppid > 0) o->last_ppid = ppid;
                if (parent_comm && parent_comm[0] && strcmp(parent_comm, "?") != 0)
                    safe_copy(o->parent_comm, parent_comm, sizeof(o->parent_comm));
                return o;
            }
        }
    }

    int slot = -1;
    if (g_offender_cnt < MAX_OFFENDERS) {
        slot = g_offender_cnt++;
    } else {
        /* 淘汰流量最小且最久未活跃的条目 */
        slot = 0;
        for (int i = 1; i < MAX_OFFENDERS; i++) {
            uint64_t a = g_offenders[i].write_bytes + g_offenders[i].read_bytes;
            uint64_t b = g_offenders[slot].write_bytes + g_offenders[slot].read_bytes;
            if (a < b || (a == b && g_offenders[i].last_seen < g_offenders[slot].last_seen))
                slot = i;
        }
    }

    offender_t *o = &g_offenders[slot];
    memset(o, 0, sizeof(*o));
    safe_copy(o->comm, c, sizeof(o->comm));
    safe_copy(o->cmdline, cmd, sizeof(o->cmdline));
    safe_copy(o->scope, s, sizeof(o->scope));
    safe_copy(o->parent_comm, (parent_comm && parent_comm[0]) ? parent_comm : "?", sizeof(o->parent_comm));
    o->last_pid = pid;
    o->last_ppid = ppid;
    o->is_container = is_container;
    o->is_kthread = is_kthread;
    o->pid_changes = 1;
    o->first_seen = time(NULL);
    o->last_seen = o->first_seen;
    o->valid = 1;
    return o;
}

static void record_offender_cadence_locked(offender_t *o, time_t now) {
    if (!o) return;
    if (o->last_burst_ts == 0) {
        o->last_burst_ts = now;
        o->burst_count = 1;
    } else if (now - o->last_burst_ts >= 2) {
        double gap = (double)(now - o->last_burst_ts);
        o->burst_gap_sum += gap;
        if (o->burst_count == 1 || gap < o->burst_gap_min) o->burst_gap_min = gap;
        if (gap > o->burst_gap_max) o->burst_gap_max = gap;
        o->burst_count++;
        o->last_burst_ts = now;
    }
    o->last_seen = now;
}

static void record_path_stat_locked(const char *path, int is_write, uint64_t bytes,
                                    const char *comm, const char *scope) {
    if (!path || !path[0] || path[0] != '/') return;
    time_t now = time(NULL);
    int slot = -1;
    int oldest = 0;

    for (int i = 0; i < g_path_cnt; i++) {
        if (g_paths[i].valid && strcmp(g_paths[i].path, path) == 0) {
            slot = i;
            break;
        }
        if (g_paths[i].last_seen < g_paths[oldest].last_seen) oldest = i;
    }
    if (slot == -1) {
        slot = (g_path_cnt < MAX_PATHS) ? g_path_cnt++ : oldest;
        memset(&g_paths[slot], 0, sizeof(path_stat_t));
        safe_copy(g_paths[slot].path, path, sizeof(g_paths[slot].path));
        g_paths[slot].valid = 1;
    }

    path_stat_t *ps = &g_paths[slot];
    if (is_write) { ps->write_bytes += bytes; ps->write_ops++; }
    else          { ps->read_bytes += bytes;  ps->read_ops++; }
    ps->win_bytes += bytes;
    if (comm && comm[0]) safe_copy(ps->main_comm, comm, sizeof(ps->main_comm));
    if (scope && scope[0]) safe_copy(ps->main_scope, scope, sizeof(ps->main_scope));
    ps->last_seen = now;
}

static int check_and_record_wakeup_locked(const struct timespec *ts, const char *disk,
                                          event_cat_t cat, uint64_t bytes,
                                          pid_t pid, const char *comm,
                                          const char *via_kthread, const char *scope,
                                          const char *path, int confidence,
                                          time_t *out_idle_sec) {
    time_t now = ts ? ts->tv_sec : time(NULL);
    if (out_idle_sec) *out_idle_sec = 0;
    int woke = 0;

    if (g_stats.is_idle) {
        time_t idle_dur = now - g_stats.idle_enter_ts;
        if (idle_dur < 0) idle_dur = 0;
        g_stats.total_idle_sec += idle_dur;
        if (idle_dur > g_stats.longest_idle_sec) g_stats.longest_idle_sec = idle_dur;
        g_stats.is_idle = 0;
        g_stats.total_wakeups++;
        g_stats.win_wakeups++;
        woke = 1;
        if (out_idle_sec) *out_idle_sec = idle_dur;

        /* 记录唤醒历史 (环形覆盖保留最近 MAX_WAKEUPS 条) */
        int idx;
        if (g_wakeup_cnt < MAX_WAKEUPS) {
            idx = g_wakeup_cnt++;
        } else {
            memmove(&g_wakeups[0], &g_wakeups[1], sizeof(wakeup_rec_t) * (MAX_WAKEUPS - 1));
            idx = MAX_WAKEUPS - 1;
        }
        wakeup_rec_t *w = &g_wakeups[idx];
        memset(w, 0, sizeof(*w));
        if (ts) w->ts = *ts; else clock_gettime(CLOCK_REALTIME, &w->ts);
        w->idle_sec = idle_dur;
        safe_copy(w->disk, disk ? disk : "-", sizeof(w->disk));
        w->cat = cat;
        w->bytes = bytes;
        w->culprit_pid = pid;
        safe_copy(w->culprit_comm, (comm && comm[0]) ? comm : "kernel", sizeof(w->culprit_comm));
        safe_copy(w->via_kthread, via_kthread ? via_kthread : "", sizeof(w->via_kthread));
        safe_copy(w->scope, (scope && scope[0]) ? scope : "Host", sizeof(w->scope));
        safe_copy(w->path, (path && path[0]) ? path : "-", sizeof(w->path));
        w->confidence = confidence;
    }
    g_stats.last_io_ts = now;
    return woke;
}

/* ==================== 实时聚合器 (降噪核心) ==================== */
static int passes_display_filters(pid_t pid, const char *comm, const char *via_kthread, uint64_t bytes) {
    if (g_filter_pid > 0 && pid != g_filter_pid) return 0;
    if (g_filter_proc && g_filter_proc[0]) {
        int m1 = (comm && strstr(comm, g_filter_proc) != NULL);
        int m2 = (via_kthread && via_kthread[0] && strstr(via_kthread, g_filter_proc) != NULL);
        if (!m1 && !m2) return 0;
    }
    if (is_excluded_comm(comm)) return 0;
    if (g_min_bytes > 0 && bytes < g_min_bytes) return 0;
    return 1;
}

static void add_to_coalescer_locked(event_cat_t cat, const char *disk,
                                    pid_t pid, pid_t ppid,
                                    const char *comm, const char *parent_comm,
                                    const char *cmdline, const char *via_kthread,
                                    const char *scope, const char *path,
                                    int confidence, uint64_t bytes,
                                    int is_wakeup, time_t idle_before,
                                    const struct timespec *ts,
                                    coalesce_bucket_t *immediate_out, int *has_immediate) {
    if (has_immediate) *has_immediate = 0;

    if (cat == CAT_CACHE && !g_show_cache) return;
    if (cat == CAT_PROBE && !g_show_probes) return;
    if (!is_wakeup && !passes_display_filters(pid, comm, via_kthread, (g_coalesce_sec <= 0) ? bytes : 0)) {
        return;
    }

    /* 原始模式 (--raw / -i 0) 或 唤醒事件：直接输出不聚合 */
    if ((g_coalesce_sec <= 0 || is_wakeup) && immediate_out && has_immediate) {
        memset(immediate_out, 0, sizeof(*immediate_out));
        immediate_out->cat = cat;
        safe_copy(immediate_out->disk, disk ? disk : "-", sizeof(immediate_out->disk));
        immediate_out->pid = pid;
        immediate_out->ppid = ppid;
        safe_copy(immediate_out->comm, (comm && comm[0]) ? comm : "?", sizeof(immediate_out->comm));
        safe_copy(immediate_out->parent_comm, (parent_comm && parent_comm[0]) ? parent_comm : "?", sizeof(immediate_out->parent_comm));
        safe_copy(immediate_out->cmdline, (cmdline && cmdline[0]) ? cmdline : immediate_out->comm, sizeof(immediate_out->cmdline));
        safe_copy(immediate_out->via_kthread, via_kthread ? via_kthread : "", sizeof(immediate_out->via_kthread));
        safe_copy(immediate_out->scope, (scope && scope[0]) ? scope : "Host", sizeof(immediate_out->scope));
        safe_copy(immediate_out->path, (path && path[0]) ? path : "-", sizeof(immediate_out->path));
        immediate_out->confidence = confidence;
        immediate_out->bytes = bytes;
        immediate_out->ops = 1;
        immediate_out->is_wakeup = is_wakeup;
        immediate_out->idle_before = idle_before;
        if (ts) { immediate_out->first_ts = *ts; immediate_out->last_ts = *ts; }
        else { clock_gettime(CLOCK_REALTIME, &immediate_out->first_ts); immediate_out->last_ts = immediate_out->first_ts; }
        immediate_out->used = 1;
        *has_immediate = 1;
        return;
    }

    int free_slot = -1;
    for (int i = 0; i < MAX_COALESCE; i++) {
        coalesce_bucket_t *b = &g_buckets[i];
        if (!b->used) {
            if (free_slot == -1) free_slot = i;
            continue;
        }
        if (b->cat == cat &&
            b->pid == pid &&
            strcmp(b->disk, disk ? disk : "-") == 0 &&
            strcmp(b->comm, (comm && comm[0]) ? comm : "?") == 0 &&
            strcmp(b->via_kthread, via_kthread ? via_kthread : "") == 0) {
            b->bytes += bytes;
            b->ops++;
            if (confidence > b->confidence) b->confidence = confidence;
            if (ts) b->last_ts = *ts;
            if (path && path[0] && strcmp(path, "-") != 0) {
                if (strcmp(b->path, "-") == 0 || !b->path[0]) {
                    safe_copy(b->path, path, sizeof(b->path));
                } else if (strcmp(b->path, path) != 0) {
                    b->extra_files++;
                }
            }
            return;
        }
    }

    if (free_slot >= 0) {
        coalesce_bucket_t *b = &g_buckets[free_slot];
        memset(b, 0, sizeof(*b));
        b->cat = cat;
        safe_copy(b->disk, disk ? disk : "-", sizeof(b->disk));
        b->pid = pid;
        b->ppid = ppid;
        safe_copy(b->comm, (comm && comm[0]) ? comm : "?", sizeof(b->comm));
        safe_copy(b->parent_comm, (parent_comm && parent_comm[0]) ? parent_comm : "?", sizeof(b->parent_comm));
        safe_copy(b->cmdline, (cmdline && cmdline[0]) ? cmdline : b->comm, sizeof(b->cmdline));
        safe_copy(b->via_kthread, via_kthread ? via_kthread : "", sizeof(b->via_kthread));
        safe_copy(b->scope, (scope && scope[0]) ? scope : "Host", sizeof(b->scope));
        safe_copy(b->path, (path && path[0]) ? path : "-", sizeof(b->path));
        b->confidence = confidence;
        b->bytes = bytes;
        b->ops = 1;
        if (ts) { b->first_ts = *ts; b->last_ts = *ts; }
        else { clock_gettime(CLOCK_REALTIME, &b->first_ts); b->last_ts = b->first_ts; }
        b->used = 1;
    }
}

static void flush_coalesce_buckets(int force_all) {
    coalesce_bucket_t ready[MAX_COALESCE];
    int ready_cnt = 0;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);

    pthread_mutex_lock(&g_data_mtx);
    for (int i = 0; i < MAX_COALESCE; i++) {
        coalesce_bucket_t *b = &g_buckets[i];
        if (!b->used) continue;
        long elapsed_ms = (now.tv_sec - b->first_ts.tv_sec) * 1000L +
                          (now.tv_nsec - b->first_ts.tv_nsec) / 1000000L;
        if (force_all || elapsed_ms >= (long)g_coalesce_sec * 1000L) {
            ready[ready_cnt++] = *b;
            b->used = 0;
        }
    }
    pthread_mutex_unlock(&g_data_mtx);

    for (int i = 0; i < ready_cnt; i++) {
        if (!ready[i].is_wakeup && g_min_bytes > 0 && ready[i].bytes < g_min_bytes)
            continue;
        emit_realtime_bucket(&ready[i]);
    }
}

/* ==================== 隔离 Ftrace 实例 (全 CPU + 内核态过滤) ==================== */
static int setup_ftrace(void) {
    if (access("/sys/kernel/tracing/events/block/block_rq_issue/enable", F_OK) == 0) {
        safe_copy(g_tracefs_root, "/sys/kernel/tracing", sizeof(g_tracefs_root));
    } else if (access("/sys/kernel/debug/tracing/events/block/block_rq_issue/enable", F_OK) == 0) {
        safe_copy(g_tracefs_root, "/sys/kernel/debug/tracing", sizeof(g_tracefs_root));
    } else {
        debug_log("tracefs not available, will use diskstats + /proc/io fallback\n");
        return -1;
    }

    /* 优先创建独立 ftrace 实例，绝不污染全局 trace buffer 或其他工具 */
    snprintf(g_trace_dir, sizeof(g_trace_dir), "%s/instances/iowatch_%d", g_tracefs_root, (int)g_self_pid);
    if (mkdir(g_trace_dir, 0755) == 0 || errno == EEXIST) {
        g_trace_is_instance = 1;
        debug_log("Created isolated ftrace instance: %s\n", g_trace_dir);
    } else {
        /* 极老内核无 instances 支持时回退到全局 tracefs */
        safe_copy(g_trace_dir, g_tracefs_root, sizeof(g_trace_dir));
        g_trace_is_instance = 0;
        char enp[600];
        snprintf(enp, sizeof(enp), "%s/events/block/block_rq_issue/enable", g_trace_dir);
        FILE *f = fopen(enp, "r");
        if (f) {
            if (fscanf(f, "%d", &g_trace_global_prev_enable) != 1) g_trace_global_prev_enable = 0;
            fclose(f);
        }
        debug_log("Fallback to global tracefs: %s\n", g_trace_dir);
    }

    char path[640];
    if (g_trace_is_instance) {
        snprintf(path, sizeof(path), "%s/buffer_size_kb", g_trace_dir);
        write_sys_file(path, "512");
        snprintf(path, sizeof(path), "%s/tracing_on", g_trace_dir);
        write_sys_file(path, "1");
    }

    /* 为 block_rq_issue 设置内核态设备过滤 (仅针对被监控磁盘及其分区，消除系统盘噪音!) */
    if (g_trace_is_instance && g_dev_cnt > 0 && g_dev_cnt <= 24) {
        char filt[1024] = {0};
        size_t pos = 0;
        for (int i = 0; i < g_dev_cnt; i++) {
            uint32_t kdev = KERNEL_MKDEV(g_devs[i].maj, g_devs[i].min);
            int w = snprintf(filt + pos, sizeof(filt) - pos, "%sdev == %u",
                             (i > 0) ? " || " : "", kdev);
            if (w < 0 || pos + (size_t)w >= sizeof(filt)) break;
            pos += (size_t)w;
        }
        snprintf(path, sizeof(path), "%s/events/block/block_rq_issue/filter", g_trace_dir);
        if (write_sys_file(path, filt) == 0) {
            debug_log("Applied kernel filter on block_rq_issue: %s\n", filt);
        } else {
            debug_log("Kernel filter on block_rq_issue failed (%s), will filter in userspace\n", strerror(errno));
        }
    }

    snprintf(path, sizeof(path), "%s/events/block/block_rq_issue/enable", g_trace_dir);
    if (write_sys_file(path, "1") != 0) {
        debug_log("Failed to enable block_rq_issue: %s\n", strerror(errno));
        if (g_trace_is_instance) rmdir(g_trace_dir);
        g_trace_is_instance = 0;
        return -1;
    }

    /* 可选：在独立实例上开启经过精确 BDI 过滤的 writeback_dirty_inode (捕获 mmap 写与 atime!) */
    if (g_trace_is_instance && g_bdi_cnt > 0 && g_bdi_cnt <= 16) {
        char wb_en[640], wb_flt[640];
        snprintf(wb_en, sizeof(wb_en), "%s/events/writeback/writeback_dirty_inode/enable", g_trace_dir);
        snprintf(wb_flt, sizeof(wb_flt), "%s/events/writeback/writeback_dirty_inode/filter", g_trace_dir);
        if (access(wb_en, W_OK) == 0 && access(wb_flt, W_OK) == 0) {
            char filt[1024] = {0};
            size_t pos = 0;
            for (int i = 0; i < g_bdi_cnt; i++) {
                int w = snprintf(filt + pos, sizeof(filt) - pos, "%sname == \"%s\"",
                                 (i > 0) ? " || " : "", g_bdi_keys[i]);
                if (w < 0 || pos + (size_t)w >= sizeof(filt)) break;
                pos += (size_t)w;
            }
            /* 仅当内核态过滤成功才启用，杜绝无关文件系统噪音 */
            if (write_sys_file(wb_flt, filt) == 0 && write_sys_file(wb_en, "1") == 0) {
                g_wb_trace_enabled = 1;
                debug_log("Enabled filtered writeback_dirty_inode: %s\n", filt);
            }
        }
    }

    /* 打开全 CPU trace_pipe (彻底修复旧版只读 cpu0 漏掉 90% 事件的严重 BUG!) */
    snprintf(path, sizeof(path), "%s/trace_pipe", g_trace_dir);
    g_trace_fd = open(path, O_RDONLY | O_NONBLOCK);
    if (g_trace_fd < 0) {
        debug_log("Failed to open %s: %s\n", path, strerror(errno));
        snprintf(path, sizeof(path), "%s/events/block/block_rq_issue/enable", g_trace_dir);
        write_sys_file(path, "0");
        if (g_wb_trace_enabled) {
            snprintf(path, sizeof(path), "%s/events/writeback/writeback_dirty_inode/enable", g_trace_dir);
            write_sys_file(path, "0");
            g_wb_trace_enabled = 0;
        }
        if (g_trace_is_instance) rmdir(g_trace_dir);
        g_trace_is_instance = 0;
        return -1;
    }

    g_trace_enabled = 1;
    return 0;
}

static void cleanup_ftrace(void) {
    if (!g_trace_enabled && g_trace_fd < 0 && !g_trace_is_instance) return;
    char path[640];

    if (g_wb_trace_enabled) {
        snprintf(path, sizeof(path), "%s/events/writeback/writeback_dirty_inode/enable", g_trace_dir);
        write_sys_file(path, "0");
        snprintf(path, sizeof(path), "%s/events/writeback/writeback_dirty_inode/filter", g_trace_dir);
        write_sys_file(path, "0");
        g_wb_trace_enabled = 0;
    }
    if (g_trace_dir[0]) {
        snprintf(path, sizeof(path), "%s/events/block/block_rq_issue/enable", g_trace_dir);
        if (g_trace_is_instance || g_trace_global_prev_enable == 0) {
            write_sys_file(path, "0");
        }
        if (g_trace_is_instance) {
            snprintf(path, sizeof(path), "%s/events/block/block_rq_issue/filter", g_trace_dir);
            write_sys_file(path, "0");
            snprintf(path, sizeof(path), "%s/tracing_on", g_trace_dir);
            write_sys_file(path, "0");
        }
    }
    if (g_trace_fd >= 0) {
        close(g_trace_fd);
        g_trace_fd = -1;
    }
    if (g_trace_is_instance && g_trace_dir[0]) {
        rmdir(g_trace_dir); /* 必须在关闭 trace_pipe 后 rmdir */
        g_trace_is_instance = 0;
    }
    g_trace_enabled = 0;
}

/* 解析 ftrace 行前缀 "<comm>-<pid> [<cpu>]"，精确分离含 '-' 的进程名(如 jbd2/sda1-8-312) */
static void parse_trace_task_prefix(const char *line, char *comm_out, size_t comm_sz, pid_t *pid_out) {
    safe_copy(comm_out, "?", comm_sz);
    *pid_out = 0;
    const char *brk = strchr(line, '[');
    if (!brk) return;
    const char *start = line;
    while (start < brk && *start == ' ') start++;
    const char *end = brk;
    while (end > start && *(end - 1) == ' ') end--;
    if (end <= start) return;

    const char *dash = end;
    while (dash > start && *(dash - 1) != '-') dash--;
    if (dash > start && *(dash - 1) == '-') {
        *pid_out = (pid_t)atoi(dash);
        size_t clen = (size_t)((dash - 1) - start);
        if (clen >= comm_sz) clen = comm_sz - 1;
        memcpy(comm_out, start, clen);
        comm_out[clen] = '\0';
    } else {
        size_t clen = (size_t)(end - start);
        if (clen >= comm_sz) clen = comm_sz - 1;
        memcpy(comm_out, start, clen);
        comm_out[clen] = '\0';
    }
}

static void handle_trace_line(const char *line) {
    if (!line || !line[0] || line[0] == '#') return;

    /* 分支 1: block_rq_issue */
    const char *blk = strstr(line, "block_rq_issue:");
    if (blk) {
        const char *p = blk + 15;
        while (*p == ' ') p++;
        unsigned int maj = 0, min = 0;
        int consumed = 0;
        if (sscanf(p, "%u,%u%n", &maj, &min, &consumed) != 2 &&
            sscanf(p, "%u:%u%n", &maj, &min, &consumed) != 2)
            return;

        /* 严格校验是否为被监控物理磁盘或其分区，彻底滤除系统盘噪音! */
        monitored_dev_t *mdev = lookup_monitored_dev(maj, min);
        if (!mdev) return;

        p += consumed;
        while (*p == ' ') p++;

        /* 解析 RWBS 标志位 (W/R/D/F/S/M/N 等) */
        char rwbs[16] = {0};
        int ri = 0;
        while (*p && !isspace((unsigned char)*p) && ri < 15) rwbs[ri++] = *p++;
        rwbs[ri] = '\0';
        if (!rwbs[0]) return;

        while (*p == ' ') p++;
        /* 正确解析内核字节数字段 (<bytes> (<cmd>) <sector> + <nr_sector> [comm]) */
        unsigned long long rq_bytes = 0;
        char *endp = NULL;
        rq_bytes = strtoull(p, &endp, 10);
        if (endp && endp > p) p = endp;

        /* 解析并提取 (<cmd>) SCSI/ATA CDB 十六进制命令，用于精准识别 hdparm/smartctl 透传 */
        char cdb_buf[48] = {0};
        const char *lp = strchr(p, '(');
        if (lp) {
            const char *rp = strchr(lp, ')');
            if (rp) {
                size_t clen = (size_t)(rp - (lp + 1));
                if (clen >= sizeof(cdb_buf)) clen = sizeof(cdb_buf) - 1;
                memcpy(cdb_buf, lp + 1, clen);
                cdb_buf[clen] = '\0';
                p = rp + 1;
            }
        }
        while (*p && !isdigit((unsigned char)*p) && *p != '[') p++;
        unsigned long long sector = 0;
        unsigned int nr_sec = 0;
        if (isdigit((unsigned char)*p)) {
            if (sscanf(p, "%llu + %u", &sector, &nr_sec) >= 1) {
                if (rq_bytes == 0 && nr_sec > 0) rq_bytes = (uint64_t)nr_sec * 512ULL;
            }
        }

        blk_event_t ev;
        memset(&ev, 0, sizeof(ev));
        clock_gettime(CLOCK_REALTIME, &ev.ts);
        ev.maj = maj;
        ev.min = min;
        safe_copy(ev.disk, mdev->name, sizeof(ev.disk));
        safe_copy(ev.cdb, cdb_buf, sizeof(ev.cdb));
        ev.sector = (uint64_t)sector;
        ev.bytes = (uint64_t)rq_bytes;
        ev.is_write   = (strchr(rwbs, 'W') != NULL);
        ev.is_read    = (strchr(rwbs, 'R') != NULL);
        ev.is_discard = (strchr(rwbs, 'D') != NULL);
        ev.is_flush   = (strchr(rwbs, 'F') != NULL);
        ev.is_sync    = (strchr(rwbs, 'S') != NULL);
        ev.is_meta    = (strchr(rwbs, 'M') != NULL);
        ev.is_passthrough = (!ev.is_write && !ev.is_read && !ev.is_discard && !ev.is_flush) ? 1 : 0;

        parse_trace_task_prefix(line, ev.comm, sizeof(ev.comm), &ev.pid);
        /* 过滤自身进程 */
        if (ev.pid == g_self_pid) return;

        /* 提取行尾 [comm] 作为补充，立即修复 ftrace 的 "<...>" 缺失名! */
        const char *tb = strrchr(p, '[');
        if (tb) {
            const char *te = strchr(tb + 1, ']');
            if (te && te > tb + 1) {
                size_t len = (size_t)(te - (tb + 1));
                if (len >= sizeof(ev.tail_comm)) len = sizeof(ev.tail_comm) - 1;
                memcpy(ev.tail_comm, tb + 1, len);
                ev.tail_comm[len] = '\0';
            }
        }
        if ((strcmp(ev.comm, "<...>") == 0 || strcmp(ev.comm, "?") == 0) &&
            ev.tail_comm[0] && strcmp(ev.tail_comm, "<...>") != 0) {
            safe_copy(ev.comm, ev.tail_comm, sizeof(ev.comm));
        }

        /* 趁短命进程(如 hdparm/smartctl，存活仅数毫秒)尚在运行，立即抓取 PPID 与 systemd/容器 scope */
        if (ev.pid > 0 && !is_kthread_comm(ev.comm)) {
            pthread_mutex_lock(&g_data_mtx);
            get_or_update_proc_locked(ev.pid, ev.comm, NULL, NULL);
            pthread_mutex_unlock(&g_data_mtx);
        }

        pthread_mutex_lock(&g_ring_mtx);
        if (g_blk_ring.count < BLK_RING_SIZE) {
            g_blk_ring.buf[g_blk_ring.tail] = ev;
            g_blk_ring.tail = (g_blk_ring.tail + 1) % BLK_RING_SIZE;
            g_blk_ring.count++;
            pthread_cond_signal(&g_ring_cnd);
        } else {
            __atomic_add_fetch(&g_stats.dropped_blk, 1, __ATOMIC_RELAXED);
        }
        pthread_mutex_unlock(&g_ring_mtx);
        return;
    }

    /* 分支 2: writeback_dirty_inode (捕获 mmap 写与精确 atime 脏标记!) */
    const char *wb = strstr(line, "writeback_dirty_inode:");
    if (wb) {
        const char *bdi_p = strstr(wb, "bdi ");
        if (!bdi_p) return;
        bdi_p += 4;
        char bdi[32] = {0};
        int bi = 0;
        while (bdi_p[bi] && bdi_p[bi] != ':' && bdi_p[bi] != ' ' && bi < 31) {
            bdi[bi] = bdi_p[bi]; bi++;
        }
        /* bdi 格式如 "8:0:" -> 再读冒号后的 minor */
        if (bdi_p[bi] == ':' && bi < 30) {
            bdi[bi++] = ':';
            while (bdi_p[bi] && isdigit((unsigned char)bdi_p[bi]) && bi < 31) {
                bdi[bi] = bdi_p[bi]; bi++;
            }
        }
        bdi[bi] = '\0';

        int bdi_ok = 0;
        for (int i = 0; i < g_bdi_cnt; i++) {
            if (strcmp(g_bdi_keys[i], bdi) == 0) { bdi_ok = 1; break; }
        }
        if (!bdi_ok) return;

        wb_event_t wev;
        memset(&wev, 0, sizeof(wev));
        clock_gettime(CLOCK_REALTIME, &wev.ts);
        safe_copy(wev.bdi, bdi, sizeof(wev.bdi));
        parse_trace_task_prefix(line, wev.comm, sizeof(wev.comm), &wev.pid);
        if (wev.pid == g_self_pid || wev.pid <= 0) return;

        const char *inop = strstr(wb, "ino=");
        if (inop) wev.inode = (ino_t)strtoull(inop + 4, NULL, 10);
        if (strstr(wb, "I_DIRTY_TIME"))  wev.is_atime = 1;
        if (strstr(wb, "I_DIRTY_SYNC"))  wev.is_sync_meta = 1;
        if (strstr(wb, "I_DIRTY_PAGES")) wev.is_pages = 1;

        pthread_mutex_lock(&g_ring_mtx);
        if (g_wb_ring.count < WB_RING_SIZE) {
            g_wb_ring.buf[g_wb_ring.tail] = wev;
            g_wb_ring.tail = (g_wb_ring.tail + 1) % WB_RING_SIZE;
            g_wb_ring.count++;
        } else {
            __atomic_add_fetch(&g_stats.dropped_wb, 1, __ATOMIC_RELAXED);
        }
        pthread_mutex_unlock(&g_ring_mtx);
    }
}

static void *trace_reader_thread(void *arg) {
    (void)arg;
    char rbuf[8192];
    char line_buf[16384];
    size_t carry = 0;

    while (!g_exit_flag) {
        struct pollfd pfds[2];
        pfds[0].fd = g_trace_fd;
        pfds[0].events = POLLIN;
        pfds[1].fd = g_stop_pipe[0];
        pfds[1].events = POLLIN;

        int ret = poll(pfds, 2, 500);
        if (ret <= 0) continue;
        if (g_exit_flag || (pfds[1].revents & POLLIN)) break;
        if (!(pfds[0].revents & POLLIN)) continue;

        ssize_t n = read(g_trace_fd, rbuf, sizeof(rbuf));
        if (n <= 0) continue;

        for (ssize_t i = 0; i < n; i++) {
            char ch = rbuf[i];
            if (ch == '\n') {
                line_buf[carry] = '\0';
                handle_trace_line(line_buf);
                carry = 0;
            } else if (carry + 1 < sizeof(line_buf)) {
                line_buf[carry++] = ch;
            }
        }
    }
    return NULL;
}

/* ==================== Fanotify 文件层生产者线程 ==================== */
static void *fan_producer_thread(void *arg) {
    (void)arg;
    char buf[FAN_BUF_SIZE];

    while (!g_exit_flag) {
        struct pollfd pfds[2];
        pfds[0].fd = g_fan_fd;
        pfds[0].events = POLLIN;
        pfds[1].fd = g_stop_pipe[0];
        pfds[1].events = POLLIN;

        int ret = poll(pfds, 2, 500);
        if (ret <= 0) continue;
        if (g_exit_flag || (pfds[1].revents & POLLIN)) break;
        if (!(pfds[0].revents & POLLIN)) continue;

        ssize_t len = read(g_fan_fd, buf, sizeof(buf));
        if (len <= 0) continue;

        struct fanotify_event_metadata *md = (struct fanotify_event_metadata *)buf;
        while (FAN_EVENT_OK(md, len)) {
            if (md->fd >= 0) {
                if (md->pid == g_self_pid || md->pid <= 0) {
                    close(md->fd);
                    goto next_ev;
                }
                char fdp[64], fpath[PATH_MAX];
                snprintf(fdp, sizeof(fdp), "/proc/self/fd/%d", md->fd);
                ssize_t rlen = readlink(fdp, fpath, sizeof(fpath) - 1);
                if (rlen > 0) {
                    fpath[rlen] = '\0'; /* 修复原版未以 '\0' 结尾导致栈垃圾字符的严重 BUG! */
                    struct stat sb;
                    ino_t ino = 0;
                    dev_t dev = 0;
                    if (fstat(md->fd, &sb) == 0) {
                        ino = sb.st_ino;
                        dev = sb.st_dev;
                    }
                    close(md->fd);

                    /* 趁进程尚存活，立即采集进程信息与 /proc/<pid>/io 增量 */
                    fan_event_t ev;
                    memset(&ev, 0, sizeof(ev));
                    clock_gettime(CLOCK_REALTIME, &ev.ts);
                    ev.pid = md->pid;
                    ev.mask = md->mask;
                    ev.inode = ino;
                    ev.dev = dev;
                    safe_copy(ev.path, fpath, sizeof(ev.path));

                    pthread_mutex_lock(&g_data_mtx);
                    proc_info_t *pi = get_or_update_proc_locked(md->pid, NULL, &ev.io_r_delta, &ev.io_w_delta);
                    if (pi) {
                        ev.ppid = pi->ppid;
                        safe_copy(ev.comm, pi->comm, sizeof(ev.comm));
                        safe_copy(ev.parent_comm, pi->parent_comm, sizeof(ev.parent_comm));
                        safe_copy(ev.cmdline, pi->cmdline, sizeof(ev.cmdline));
                        safe_copy(ev.scope, pi->scope, sizeof(ev.scope));
                        ev.is_container = pi->is_container;
                        ev.is_kthread = pi->is_kthread;
                        safe_copy(pi->last_path, fpath, sizeof(pi->last_path));
                        pi->last_path_ts = ev.ts.tv_sec;
                    } else {
                        safe_copy(ev.comm, "?", sizeof(ev.comm));
                        safe_copy(ev.parent_comm, "?", sizeof(ev.parent_comm));
                        safe_copy(ev.scope, "Host", sizeof(ev.scope));
                    }
                    pthread_mutex_unlock(&g_data_mtx);

                    pthread_mutex_lock(&g_ring_mtx);
                    if (g_fan_ring.count < FAN_RING_SIZE) {
                        g_fan_ring.buf[g_fan_ring.tail] = ev;
                        g_fan_ring.tail = (g_fan_ring.tail + 1) % FAN_RING_SIZE;
                        g_fan_ring.count++;
                        pthread_cond_signal(&g_ring_cnd);
                    } else {
                        __atomic_add_fetch(&g_stats.dropped_fan, 1, __ATOMIC_RELAXED);
                    }
                    pthread_mutex_unlock(&g_ring_mtx);
                } else {
                    close(md->fd);
                }
            }
        next_ev:
            md = FAN_EVENT_NEXT(md, len);
        }
    }
    return NULL;
}

/* ==================== /proc/diskstats 与 ZFS TXG 真值采集 ==================== */
static void read_diskstats_deltas(uint64_t *delta_r_bytes, uint64_t *delta_w_bytes,
                                  char *active_disk_out, size_t active_disk_sz) {
    if (delta_r_bytes) *delta_r_bytes = 0;
    if (delta_w_bytes) *delta_w_bytes = 0;
    if (active_disk_out && active_disk_sz > 0) active_disk_out[0] = '\0';

    FILE *f = fopen("/proc/diskstats", "r");
    if (!f) return;

    struct { int idx; unsigned long long r_ios, r_sec, w_ios, w_sec; } samples[MAX_DISKS];
    int scnt = 0;

    char line[512], name[64];
    while (fgets(line, sizeof(line), f)) {
        unsigned long long r_ios = 0, r_sec = 0, w_ios = 0, w_sec = 0;
        /* 字段: maj min name r_ios r_merges r_sec r_ticks w_ios w_merges w_sec ... */
        if (sscanf(line, "%*u %*u %63s %llu %*u %llu %*u %llu %*u %llu",
                   name, &r_ios, &r_sec, &w_ios, &w_sec) != 5)
            continue;

        for (int i = 0; i < g_disk_cnt; i++) {
            if (strcmp(name, g_disks[i].name) == 0 && scnt < MAX_DISKS) {
                samples[scnt].idx = i;
                samples[scnt].r_ios = r_ios;
                samples[scnt].r_sec = r_sec;
                samples[scnt].w_ios = w_ios;
                samples[scnt].w_sec = w_sec;
                scnt++;
                break;
            }
        }
    }
    fclose(f);

    if (scnt == 0) return;
    pthread_mutex_lock(&g_data_mtx);
    for (int k = 0; k < scnt; k++) {
        disk_info_t *di = &g_disks[samples[k].idx];
        uint64_t r_sec = (uint64_t)samples[k].r_sec;
        uint64_t w_sec = (uint64_t)samples[k].w_sec;
        uint64_t r_ios = (uint64_t)samples[k].r_ios;
        uint64_t w_ios = (uint64_t)samples[k].w_ios;
        if (di->diskstats_init) {
            uint64_t dr  = (r_sec >= di->last_r_sec) ? (r_sec - di->last_r_sec) * 512ULL : 0;
            uint64_t dw  = (w_sec >= di->last_w_sec) ? (w_sec - di->last_w_sec) * 512ULL : 0;
            uint64_t dri = (r_ios >= di->last_r_ios) ? (r_ios - di->last_r_ios) : 0;
            uint64_t dwi = (w_ios >= di->last_w_ios) ? (w_ios - di->last_w_ios) : 0;

            di->total_r_bytes += dr;
            di->total_w_bytes += dw;
            di->total_r_ios   += dri;
            di->total_w_ios   += dwi;
            di->win_r_bytes   += dr;
            di->win_w_bytes   += dw;

            if (delta_r_bytes) *delta_r_bytes += dr;
            if (delta_w_bytes) *delta_w_bytes += dw;
            if ((dr > 0 || dw > 0) && active_disk_out && !active_disk_out[0]) {
                safe_copy(active_disk_out, di->name, active_disk_sz);
            }
        }
        di->last_r_sec = r_sec;
        di->last_w_sec = w_sec;
        di->last_r_ios = r_ios;
        di->last_w_ios = w_ios;
        di->diskstats_init = 1;
    }
    pthread_mutex_unlock(&g_data_mtx);
}

/* 真实解析 OpenZFS /proc/spl/kstat/zfs/<pool>/txgs 表格中状态为 'C' 的最新已提交 TXG */
static uint64_t poll_zfs_txg_commits(void) {
    if (!g_zfs_txg_enabled || !g_zfs_pool[0]) return 0;
    char txg_path[256];
    snprintf(txg_path, sizeof(txg_path), "/proc/spl/kstat/zfs/%s/txgs", g_zfs_pool);
    FILE *tf = fopen(txg_path, "r");
    if (!tf) return 0;

    char line[512];
    uint64_t max_committed = g_zfs_last_txg;
    uint64_t committed_bytes = 0;
    while (fgets(line, sizeof(line), tf)) {
        unsigned long long txg = 0, birth = 0, ndirty = 0, nread = 0, nwritten = 0;
        char state = 0;
        if (sscanf(line, "%llu %llu %c %llu %llu %llu",
                   &txg, &birth, &state, &ndirty, &nread, &nwritten) == 6) {
            if (state == 'C' && txg > g_zfs_last_txg && nwritten > 0) {
                if (txg > max_committed) max_committed = txg;
                committed_bytes += (uint64_t)nwritten;
            }
        }
    }
    fclose(tf);

    if (max_committed > g_zfs_last_txg) {
        if (g_zfs_last_txg > 0) {
            pthread_mutex_lock(&g_data_mtx);
            g_stats.zfs_txg_commits++;
            pthread_mutex_unlock(&g_data_mtx);
        }
        g_zfs_last_txg = max_committed;
        return committed_bytes;
    }
    return 0;
}

/* ==================== 统一分析关联线程 (零锁竞争/精确归因) ==================== */
static void process_single_blk_event(const blk_event_t *ev) {
    monitored_dev_t *mdev = lookup_monitored_dev(ev->maj, ev->min);
    if (!mdev) return;

    const char *phys_disk = mdev->phys_disk[0] ? mdev->phys_disk : mdev->name;
    int is_write = (ev->is_write || ev->is_discard || ev->is_flush) ? 1 : 0;
    int is_kth = (ev->pid <= 0 || is_kthread_comm(ev->comm));

    coalesce_bucket_t imm;
    int has_imm = 0;

    pthread_mutex_lock(&g_data_mtx);
    time_t now = ev->ts.tv_sec;

    /* 1. 先判定是否为 Swap 或 同盘兄弟分区 I/O */
    if (mdev->is_swap || strncmp(ev->comm, "kswapd", 6) == 0) {
        g_stats.swap_ops++;
        g_stats.swap_bytes += ev->bytes;
        if (is_write) { g_stats.phys_w_ops++; g_stats.phys_w_bytes += ev->bytes; g_stats.win_w_ops++; g_stats.win_w_bytes += ev->bytes; }
        else          { g_stats.phys_r_ops++; g_stats.phys_r_bytes += ev->bytes; g_stats.win_r_ops++; g_stats.win_r_bytes += ev->bytes; }

        char spath[256];
        snprintf(spath, sizeof(spath), "swap:%s", mdev->name);
        offender_t *o = get_or_create_offender_locked(ev->comm[0] ? ev->comm : "kswapd0",
                                                      spath, "Host/SWAP", "kthreadd",
                                                      ev->pid, 2, 0, 1);
        if (is_write) { o->write_bytes += ev->bytes; o->write_ops++; o->win_write_bytes += ev->bytes; }
        else          { o->read_bytes += ev->bytes;  o->read_ops++;  o->win_read_bytes += ev->bytes; }
        o->win_ops++;
        record_offender_cadence_locked(o, now);

        time_t idle_sec = 0;
        int woke = check_and_record_wakeup_locked(&ev->ts, phys_disk, CAT_SWAP, ev->bytes,
                                                  ev->pid, o->comm, "", "Host/SWAP", spath, 100, &idle_sec);
        if (woke) o->wakeups++;
        add_to_coalescer_locked(CAT_SWAP, phys_disk, ev->pid, 2, o->comm, "kthreadd",
                                spath, "", "Host/SWAP", spath, 100, ev->bytes, woke, idle_sec,
                                &ev->ts, &imm, &has_imm);
        pthread_mutex_unlock(&g_data_mtx);
        if (has_imm) emit_realtime_bucket(&imm);
        return;
    }

    if (!mdev->is_target_dev && !mdev->is_whole_disk) {
        /* 明确的兄弟分区活动 (例如监控 sda2，但 sda1 正在读写) */
        g_stats.sibling_ops++;
        g_stats.sibling_bytes += ev->bytes;
        if (is_write) { g_stats.phys_w_ops++; g_stats.phys_w_bytes += ev->bytes; g_stats.win_w_ops++; g_stats.win_w_bytes += ev->bytes; }
        else          { g_stats.phys_r_ops++; g_stats.phys_r_bytes += ev->bytes; g_stats.win_r_ops++; g_stats.win_r_bytes += ev->bytes; }

        char spath[320];
        snprintf(spath, sizeof(spath), "sibling:%s (%s)",
                 mdev->name, mdev->sibling_mount[0] ? mdev->sibling_mount : "unmounted");
        proc_info_t *pi = (!is_kth && ev->pid > 0) ? get_or_update_proc_locked(ev->pid, ev->comm, NULL, NULL) : NULL;
        const char *c_comm = pi ? pi->comm : (ev->comm[0] ? ev->comm : "kernel");
        const char *c_scope = pi ? pi->scope : "Sibling";
        offender_t *o = get_or_create_offender_locked(c_comm, pi ? pi->cmdline : spath, c_scope,
                                                      pi ? pi->parent_comm : "?", ev->pid,
                                                      pi ? pi->ppid : -1, pi ? pi->is_container : 0, is_kth);
        if (is_write) { o->write_bytes += ev->bytes; o->write_ops++; o->win_write_bytes += ev->bytes; }
        else          { o->read_bytes += ev->bytes;  o->read_ops++;  o->win_read_bytes += ev->bytes; }
        o->win_ops++;
        record_offender_cadence_locked(o, now);

        time_t idle_sec = 0;
        int woke = check_and_record_wakeup_locked(&ev->ts, phys_disk, CAT_SIBLING, ev->bytes,
                                                  ev->pid, c_comm, "", c_scope, spath, 100, &idle_sec);
        if (woke) o->wakeups++;
        add_to_coalescer_locked(CAT_SIBLING, phys_disk, ev->pid, pi ? pi->ppid : -1, c_comm,
                                pi ? pi->parent_comm : "?", pi ? pi->cmdline : c_comm, "",
                                c_scope, spath, 100, ev->bytes, woke, idle_sec,
                                &ev->ts, &imm, &has_imm);
        pthread_mutex_unlock(&g_data_mtx);
        if (has_imm) emit_realtime_bucket(&imm);
        return;
    }

    /* 1.5 专门处理非数据扇区的 SCSI/ATA 透传控制指令 (rwbs="N", 如 hdparm / smartctl) */
    if (ev->is_passthrough) {
        proc_info_t *pi = (!is_kth && ev->pid > 0) ? get_or_update_proc_locked(ev->pid, ev->comm, NULL, NULL) : NULL;
        const char *c_comm  = pi ? pi->comm : (ev->comm[0] ? ev->comm : (ev->tail_comm[0] ? ev->tail_comm : "kernel"));
        const char *c_pcomm = pi ? pi->parent_comm : "?";
        const char *c_cmd   = pi ? pi->cmdline : c_comm;
        const char *c_scope = pi ? pi->scope : (is_kth ? "Kernel" : "Host");
        pid_t c_ppid = pi ? pi->ppid : -1;
        int c_is_ct = pi ? pi->is_container : 0;

        char desc[256];
        describe_passthrough_cdb(ev->cdb, c_comm, ev->bytes, desc, sizeof(desc));

        /* 严格区分：不唤醒硬盘的无害探测 (hdparm -C / smartctl -n standby) vs 无保护的潜在唤醒轮询 */
        int sleep_safe = is_passthrough_sleep_safe_locked(c_comm, c_cmd, c_scope, ev->cdb, ev->bytes);
        if (sleep_safe) {
            g_stats.probe_ops++;
            g_stats.win_probe_ops++;
            record_safe_probe_source_locked(c_comm, c_scope);
            /* 无害探测绝不计入嫌疑排名，也绝不打断磁盘 IDLE 静默判定；仅 --show-probes 时在实时流显示 */
            if (g_show_probes) {
                char safe_desc[300];
                snprintf(safe_desc, sizeof(safe_desc), "%s [%s]", desc,
                         g_is_cn ? "休眠安全/不唤醒" : "sleep-safe");
                add_to_coalescer_locked(CAT_PROBE, phys_disk, ev->pid, c_ppid, c_comm, c_pcomm,
                                        c_cmd, "", c_scope, safe_desc, 100, ev->bytes,
                                        0, 0, &ev->ts, &imm, &has_imm);
            }
            pthread_mutex_unlock(&g_data_mtx);
            if (has_imm) emit_realtime_bucket(&imm);
            return;
        }

        /* 真正可能影响休眠的无保护透传查询 (如未带 -n standby 的 smartctl) */
        g_stats.ioctl_ops++;
        g_stats.ioctl_bytes += ev->bytes;
        g_stats.win_ioctl_ops++;
        g_stats.win_ioctl_bytes += ev->bytes;

        offender_t *o = get_or_create_offender_locked(c_comm, c_cmd, c_scope, c_pcomm,
                                                      ev->pid, c_ppid, c_is_ct, is_kth);
        o->ioctl_ops++;
        o->ioctl_bytes += ev->bytes;
        o->win_ioctl_bytes += ev->bytes;
        o->win_ops++;
        record_offender_cadence_locked(o, now);

        time_t idle_sec = 0;
        int woke = 0;
        if (g_stats.is_idle) {
            woke = check_and_record_wakeup_locked(&ev->ts, phys_disk, CAT_IOCTL, ev->bytes,
                                                  ev->pid, c_comm, "", c_scope, desc, 100, &idle_sec);
            if (woke) o->wakeups++;
        }

        add_to_coalescer_locked(CAT_IOCTL, phys_disk, ev->pid, c_ppid, c_comm, c_pcomm,
                                c_cmd, "", c_scope, desc, 100, ev->bytes,
                                woke, idle_sec, &ev->ts, &imm, &has_imm);
        pthread_mutex_unlock(&g_data_mtx);
        if (has_imm) emit_realtime_bucket(&imm);
        return;
    }

    /* 2. 目标物理盘/分区事件：细分事件类型 */
    event_cat_t cat = CAT_WRITE;
    if (ev->is_discard)     { cat = CAT_DISCARD; g_stats.discard_ops++; }
    else if (ev->is_flush && !ev->is_write && !ev->is_read) { cat = CAT_SYNC; g_stats.sync_ops++; g_stats.win_sync_ops++; }
    else if (ev->is_read && !ev->is_write) { cat = CAT_READ; }
    else if (ev->is_meta)   { cat = CAT_META; g_stats.meta_ops++; }
    else if (ev->is_sync)   { cat = CAT_WRITE; g_stats.sync_ops++; g_stats.win_sync_ops++; }
    else                    { cat = CAT_WRITE; }

    if (strncmp(ev->comm, "jbd2/", 5) == 0) {
        g_stats.jbd2_ops++;
        g_stats.jbd2_bytes += ev->bytes;
    }

    if (is_write) { g_stats.phys_w_ops++; g_stats.phys_w_bytes += ev->bytes; g_stats.win_w_ops++; g_stats.win_w_bytes += ev->bytes; }
    else          { g_stats.phys_r_ops++; g_stats.phys_r_bytes += ev->bytes; g_stats.win_r_ops++; g_stats.win_r_bytes += ev->bytes; }

    /* 3. 归因决策：直接用户进程 vs 内核异步刷盘归因 vs 真正幽灵/内核 I/O */
    pid_t attr_pid = ev->pid;
    pid_t attr_ppid = -1;
    char attr_comm[COMM_LEN] = {0};
    char attr_pcomm[COMM_LEN] = "?";
    char attr_cmd[CMDLINE_LEN] = {0};
    char attr_scope[SCOPE_LEN] = "Host";
    char attr_path[PATH_MAX] = "-";
    char via_kth[COMM_LEN] = {0};
    int attr_is_ct = 0;
    int attr_is_kth = is_kth;
    int conf = 100;

    if (!is_kth && ev->pid > 0) {
        /* 块层请求直接由用户进程发起 (同步读 / O_DIRECT / fsync) -> 100% 确定! */
        proc_info_t *pi = get_or_update_proc_locked(ev->pid, ev->comm, NULL, NULL);
        if (pi) {
            attr_ppid = pi->ppid;
            safe_copy(attr_comm, pi->comm, sizeof(attr_comm));
            safe_copy(attr_pcomm, pi->parent_comm, sizeof(attr_pcomm));
            safe_copy(attr_cmd, pi->cmdline, sizeof(attr_cmd));
            safe_copy(attr_scope, pi->scope, sizeof(attr_scope));
            attr_is_ct = pi->is_container;
            attr_is_kth = pi->is_kthread;
            if (pi->last_path[0] && now - pi->last_path_ts <= 30) {
                safe_copy(attr_path, pi->last_path, sizeof(attr_path));
            }
        } else {
            safe_copy(attr_comm, ev->comm, sizeof(attr_comm));
            safe_copy(attr_cmd, ev->comm, sizeof(attr_cmd));
        }
    } else {
        /* 由内核线程 (jbd2 / kworker / flush / xfsaild / txg_sync / swapper) 发起 */
        const char *kname = ev->comm[0] ? ev->comm : (ev->tail_comm[0] ? ev->tail_comm : "kernel");
        if (is_write) {
            int dconf = 0;
            dirty_entry_t *culprit = find_best_dirty_culprit_locked(now, ev->is_meta, &dconf);
            if (culprit && dconf >= 30) {
                /* 成功归因至弄脏页缓存的真实用户进程! */
                attr_pid = culprit->pid;
                attr_ppid = culprit->ppid;
                safe_copy(attr_comm, culprit->comm, sizeof(attr_comm));
                safe_copy(attr_pcomm, culprit->parent_comm, sizeof(attr_pcomm));
                safe_copy(attr_cmd, culprit->cmdline, sizeof(attr_cmd));
                safe_copy(attr_scope, culprit->scope, sizeof(attr_scope));
                attr_is_ct = culprit->is_container;
                attr_is_kth = 0;
                safe_copy(via_kth, kname, sizeof(via_kth));
                if (culprit->path[0]) safe_copy(attr_path, culprit->path, sizeof(attr_path));
                conf = dconf;
                if (culprit->is_atime_only) {
                    cat = CAT_META;
                    g_stats.atime_ops++;
                }
            } else {
                /* 没有任何近期用户写/脏页记录：诚实标记为 GHOST / 内核自主 I/O，绝不乱冤枉无辜进程! */
                cat = CAT_GHOST;
                g_stats.ghost_ops++;
                g_stats.ghost_bytes += ev->bytes;
                g_stats.win_ghost_ops++;
                safe_copy(attr_comm, kname, sizeof(attr_comm));
                safe_copy(attr_cmd, kname, sizeof(attr_cmd));
                safe_copy(attr_scope, "Kernel", sizeof(attr_scope));
                safe_copy(attr_path, g_is_cn ? "(无文件层记录/内核或底层设备活动)" : "(no file event / kernel or raw dev)", sizeof(attr_path));
                attr_is_kth = 1;
                conf = 0;
            }
        } else {
            /* 内核线程发起的读 (如预读 / RAID校验 / 元数据读 / SMART) */
            safe_copy(attr_comm, kname, sizeof(attr_comm));
            safe_copy(attr_cmd, kname, sizeof(attr_cmd));
            safe_copy(attr_scope, "Kernel", sizeof(attr_scope));
            attr_is_kth = 1;
            if (strncmp(kname, "swapper", 7) == 0 || strncmp(kname, "<idle>", 6) == 0) {
                cat = CAT_GHOST;
                g_stats.ghost_ops++;
                g_stats.ghost_bytes += ev->bytes;
                g_stats.win_ghost_ops++;
                conf = 0;
            }
        }
    }

    /* 4. 更新长期统计与热点路径 */
    offender_t *o = get_or_create_offender_locked(attr_comm, attr_cmd, attr_scope,
                                                  attr_pcomm, attr_pid, attr_ppid,
                                                  attr_is_ct, attr_is_kth);
    if (is_write) {
        o->write_bytes += ev->bytes;
        o->write_ops++;
        o->win_write_bytes += ev->bytes;
    } else {
        o->read_bytes += ev->bytes;
        o->read_ops++;
        o->win_read_bytes += ev->bytes;
    }
    o->win_ops++;
    if (ev->is_sync || ev->is_flush) o->sync_ops++;
    if (ev->is_meta || cat == CAT_META) o->meta_ops++;
    if (via_kth[0]) o->attributed_bytes += ev->bytes;
    else o->direct_bytes += ev->bytes;
    record_offender_cadence_locked(o, now);
    if (attr_path[0] == '/') {
        update_offender_top_path_locked(o, attr_path, ev->bytes);
        record_path_stat_locked(attr_path, is_write, ev->bytes, attr_comm, attr_scope);
    }

    time_t idle_sec = 0;
    int woke = check_and_record_wakeup_locked(&ev->ts, phys_disk, cat, ev->bytes,
                                              attr_pid, attr_comm, via_kth, attr_scope,
                                              attr_path, conf, &idle_sec);
    if (woke) o->wakeups++;

    add_to_coalescer_locked(cat, phys_disk, attr_pid, attr_ppid, attr_comm, attr_pcomm,
                            attr_cmd, via_kth, attr_scope, attr_path, conf, ev->bytes,
                            woke, idle_sec, &ev->ts, &imm, &has_imm);
    pthread_mutex_unlock(&g_data_mtx);

    if (has_imm) emit_realtime_bucket(&imm);
}

/* 当 tracefs 不可用时的精准兜底模式：严格分离 R/W 物理增量 + /proc/<pid>/io 核验 */
static void fallback_correlate_diskstats(uint64_t dr_bytes, uint64_t dw_bytes,
                                         const char *disk,
                                         fan_event_t *recent_reads, int rcnt,
                                         fan_event_t *recent_writes, int wcnt) {
    struct timespec now_ts;
    clock_gettime(CLOCK_REALTIME, &now_ts);
    const char *dname = (disk && disk[0]) ? disk : (g_disk_cnt > 0 ? g_disks[0].name : "disk");

    /* 处理物理写增量：仅归因于写事件或近期脏页持有者，绝不误判纯读 FAN_OPEN */
    if (dw_bytes > 0) {
        coalesce_bucket_t imm;
        int has_imm = 0;
        pthread_mutex_lock(&g_data_mtx);
        g_stats.phys_w_bytes += dw_bytes;
        g_stats.phys_w_ops++;
        g_stats.win_w_bytes += dw_bytes;
        g_stats.win_w_ops++;

        int attributed = 0;
        if (wcnt > 0) {
            uint64_t share = dw_bytes / (uint64_t)wcnt;
            if (share == 0) share = dw_bytes;
            for (int i = 0; i < wcnt; i++) {
                fan_event_t *fe = &recent_writes[i];
                offender_t *o = get_or_create_offender_locked(fe->comm, fe->cmdline, fe->scope,
                                                              fe->parent_comm, fe->pid, fe->ppid,
                                                              fe->is_container, fe->is_kthread);
                o->write_bytes += share;
                o->write_ops++;
                o->win_write_bytes += share;
                o->win_ops++;
                record_offender_cadence_locked(o, now_ts.tv_sec);
                update_offender_top_path_locked(o, fe->path, share);
                record_path_stat_locked(fe->path, 1, share, fe->comm, fe->scope);

                time_t idle_sec = 0;
                int woke = check_and_record_wakeup_locked(&fe->ts, dname, CAT_WRITE, share,
                                                          fe->pid, fe->comm, "", fe->scope,
                                                          fe->path, 85, &idle_sec);
                if (woke) o->wakeups++;
                add_to_coalescer_locked(CAT_WRITE, dname, fe->pid, fe->ppid, fe->comm, fe->parent_comm,
                                        fe->cmdline, "", fe->scope, fe->path, 85, share,
                                        woke, idle_sec, &fe->ts, &imm, &has_imm);
                if (has_imm) {
                    pthread_mutex_unlock(&g_data_mtx);
                    emit_realtime_bucket(&imm);
                    pthread_mutex_lock(&g_data_mtx);
                    has_imm = 0;
                }
            }
            attributed = 1;
        } else {
            int conf = 0;
            dirty_entry_t *d = find_best_dirty_culprit_locked(now_ts.tv_sec, 0, &conf);
            if (d && conf >= 30) {
                offender_t *o = get_or_create_offender_locked(d->comm, d->cmdline, d->scope,
                                                              d->parent_comm, d->pid, d->ppid,
                                                              d->is_container, 0);
                o->write_bytes += dw_bytes;
                o->write_ops++;
                o->attributed_bytes += dw_bytes;
                o->win_write_bytes += dw_bytes;
                o->win_ops++;
                record_offender_cadence_locked(o, now_ts.tv_sec);
                if (d->path[0] == '/') {
                    update_offender_top_path_locked(o, d->path, dw_bytes);
                    record_path_stat_locked(d->path, 1, dw_bytes, d->comm, d->scope);
                }
                time_t idle_sec = 0;
                int woke = check_and_record_wakeup_locked(&now_ts, dname, CAT_WRITE, dw_bytes,
                                                          d->pid, d->comm, "writeback", d->scope,
                                                          d->path, conf, &idle_sec);
                if (woke) o->wakeups++;
                add_to_coalescer_locked(CAT_WRITE, dname, d->pid, d->ppid, d->comm, d->parent_comm,
                                        d->cmdline, "writeback", d->scope, d->path, conf, dw_bytes,
                                        woke, idle_sec, &now_ts, &imm, &has_imm);
                attributed = 1;
            }
        }
        if (!attributed) {
            g_stats.ghost_ops++;
            g_stats.ghost_bytes += dw_bytes;
            g_stats.win_ghost_ops++;
            offender_t *o = get_or_create_offender_locked("kernel/ghost", "unattributed-write", "Kernel",
                                                          "?", 0, 0, 0, 1);
            o->write_bytes += dw_bytes;
            o->write_ops++;
            o->win_write_bytes += dw_bytes;
            o->win_ops++;
            record_offender_cadence_locked(o, now_ts.tv_sec);
            time_t idle_sec = 0;
            int woke = check_and_record_wakeup_locked(&now_ts, dname, CAT_GHOST, dw_bytes,
                                                      0, "kernel/ghost", "", "Kernel",
                                                      "(no fanotify write)", 0, &idle_sec);
            if (woke) o->wakeups++;
            add_to_coalescer_locked(CAT_GHOST, dname, 0, 0, "kernel/ghost", "?", "kernel/ghost",
                                    "", "Kernel", "(no fanotify write)", 0, dw_bytes,
                                    woke, idle_sec, &now_ts, &imm, &has_imm);
        }
        pthread_mutex_unlock(&g_data_mtx);
        if (has_imm) emit_realtime_bucket(&imm);
    }

    /* 处理物理读增量：仅归因于读事件(且优先 /proc/<pid>/io read_bytes 增长者) */
    if (dr_bytes > 0) {
        coalesce_bucket_t imm;
        int has_imm = 0;
        pthread_mutex_lock(&g_data_mtx);
        g_stats.phys_r_bytes += dr_bytes;
        g_stats.phys_r_ops++;
        g_stats.win_r_bytes += dr_bytes;
        g_stats.win_r_ops++;

        fan_event_t *best_r = NULL;
        for (int i = 0; i < rcnt; i++) {
            if (!best_r || recent_reads[i].io_r_delta > best_r->io_r_delta) {
                best_r = &recent_reads[i];
            }
        }
        if (best_r) {
            int conf = (best_r->io_r_delta > 0) ? 90 : 65;
            offender_t *o = get_or_create_offender_locked(best_r->comm, best_r->cmdline, best_r->scope,
                                                          best_r->parent_comm, best_r->pid, best_r->ppid,
                                                          best_r->is_container, best_r->is_kthread);
            o->read_bytes += dr_bytes;
            o->read_ops++;
            o->win_read_bytes += dr_bytes;
            o->win_ops++;
            record_offender_cadence_locked(o, now_ts.tv_sec);
            update_offender_top_path_locked(o, best_r->path, dr_bytes);
            record_path_stat_locked(best_r->path, 0, dr_bytes, best_r->comm, best_r->scope);
            time_t idle_sec = 0;
            int woke = check_and_record_wakeup_locked(&best_r->ts, dname, CAT_READ, dr_bytes,
                                                      best_r->pid, best_r->comm, "", best_r->scope,
                                                      best_r->path, conf, &idle_sec);
            if (woke) o->wakeups++;
            add_to_coalescer_locked(CAT_READ, dname, best_r->pid, best_r->ppid, best_r->comm,
                                    best_r->parent_comm, best_r->cmdline, "", best_r->scope,
                                    best_r->path, conf, dr_bytes, woke, idle_sec,
                                    &best_r->ts, &imm, &has_imm);
        } else {
            g_stats.ghost_ops++;
            g_stats.ghost_bytes += dr_bytes;
            g_stats.win_ghost_ops++;
            offender_t *o = get_or_create_offender_locked("unattributed-read", "read", "Host",
                                                          "?", 0, 0, 0, 0);
            o->read_bytes += dr_bytes;
            o->read_ops++;
            o->win_read_bytes += dr_bytes;
            o->win_ops++;
            record_offender_cadence_locked(o, now_ts.tv_sec);
            time_t idle_sec = 0;
            int woke = check_and_record_wakeup_locked(&now_ts, dname, CAT_GHOST, dr_bytes,
                                                      0, "unattributed-read", "", "Host",
                                                      "(use -R or tracefs for read paths)", 0, &idle_sec);
            if (woke) o->wakeups++;
            add_to_coalescer_locked(CAT_GHOST, dname, 0, 0, "unattributed-read", "?", "read",
                                    "", "Host", "(use -R or tracefs for read paths)", 0, dr_bytes,
                                    woke, idle_sec, &now_ts, &imm, &has_imm);
        }
        pthread_mutex_unlock(&g_data_mtx);
        if (has_imm) emit_realtime_bucket(&imm);
    }
}

static void drain_all_rings_once(void) {
    /* 1. 优先消费 fanotify 事件 -> 更新 inode 路径表与脏数据表 */
    static fan_event_t fan_batch[256];
    static fan_event_t r_events[64];
    static fan_event_t w_events[64];
    int r_cnt = 0, w_cnt = 0;

    for (;;) {
        int n = 0;
        pthread_mutex_lock(&g_ring_mtx);
        while (n < 256 && g_fan_ring.count > 0) {
            fan_batch[n++] = g_fan_ring.buf[g_fan_ring.head];
            g_fan_ring.head = (g_fan_ring.head + 1) % FAN_RING_SIZE;
            g_fan_ring.count--;
        }
        pthread_mutex_unlock(&g_ring_mtx);
        if (n == 0) break;

        for (int i = 0; i < n; i++) {
            fan_event_t *fe = &fan_batch[i];
            int is_w = (fe->mask & (FAN_MODIFY | FAN_CLOSE_WRITE)) ? 1 : 0;

            coalesce_bucket_t imm;
            int has_imm = 0;
            pthread_mutex_lock(&g_data_mtx);
            record_inode_path_locked(fe->inode, fe->path);
            if (is_w) {
                record_dirty_locked(fe->inode, fe->dev, fe->pid, fe->ppid,
                                    fe->comm, fe->parent_comm, fe->cmdline, fe->scope,
                                    fe->is_container, fe->path, fe->io_w_delta, 0, 0);
                if (!g_trace_enabled && w_cnt < 64) w_events[w_cnt++] = *fe;
            } else {
                /* 读/打开事件：仅记录缓存命中计数，不盲目当作真实物理 I/O 刷屏 */
                g_stats.cache_hits++;
                offender_t *o = get_or_create_offender_locked(fe->comm, fe->cmdline, fe->scope,
                                                              fe->parent_comm, fe->pid, fe->ppid,
                                                              fe->is_container, fe->is_kthread);
                o->cache_hits++;
                if (!g_trace_enabled && r_cnt < 64) r_events[r_cnt++] = *fe;
                if (g_show_cache) {
                    add_to_coalescer_locked(CAT_CACHE, g_disk_cnt > 0 ? g_disks[0].name : "-",
                                            fe->pid, fe->ppid, fe->comm, fe->parent_comm,
                                            fe->cmdline, "", fe->scope, fe->path, 100, 0,
                                            0, 0, &fe->ts, &imm, &has_imm);
                }
            }
            pthread_mutex_unlock(&g_data_mtx);
            if (has_imm) emit_realtime_bucket(&imm);
        }
    }

    /* 2. 消费内核 writeback_dirty_inode 事件 (捕获 mmap 与精确 atime!) */
    static wb_event_t wb_batch[256];
    for (;;) {
        int n = 0;
        pthread_mutex_lock(&g_ring_mtx);
        while (n < 256 && g_wb_ring.count > 0) {
            wb_batch[n++] = g_wb_ring.buf[g_wb_ring.head];
            g_wb_ring.head = (g_wb_ring.head + 1) % WB_RING_SIZE;
            g_wb_ring.count--;
        }
        pthread_mutex_unlock(&g_ring_mtx);
        if (n == 0) break;

        pthread_mutex_lock(&g_data_mtx);
        for (int i = 0; i < n; i++) {
            wb_event_t *w = &wb_batch[i];
            if (is_kthread_comm(w->comm)) continue;
            uint64_t r_d = 0, w_d = 0;
            proc_info_t *pi = get_or_update_proc_locked(w->pid, w->comm, &r_d, &w_d);
            const char *known_path = lookup_inode_path_locked(w->inode);
            if (!known_path && pi && pi->last_path[0]) known_path = pi->last_path;
            int atime_only = (w->is_atime && !w->is_pages) ? 1 : 0;
            if (atime_only) g_stats.atime_ops++;

            record_dirty_locked(w->inode, 0, w->pid, pi ? pi->ppid : -1,
                                pi ? pi->comm : w->comm,
                                pi ? pi->parent_comm : "?",
                                pi ? pi->cmdline : w->comm,
                                pi ? pi->scope : "Host",
                                pi ? pi->is_container : 0,
                                known_path ? known_path : "",
                                w_d, atime_only, 1);
        }
        pthread_mutex_unlock(&g_data_mtx);
    }

    /* 3. 读取 /proc/diskstats 物理盘真值增量 */
    uint64_t dr_bytes = 0, dw_bytes = 0;
    char active_disk[32] = {0};
    read_diskstats_deltas(&dr_bytes, &dw_bytes, active_disk, sizeof(active_disk));

    /* 4. 消费块层事件 (高精度模式) 或 执行 diskstats 兜底模式 */
    if (g_trace_enabled) {
        static blk_event_t blk_batch[256];
        for (;;) {
            int n = 0;
            pthread_mutex_lock(&g_ring_mtx);
            while (n < 256 && g_blk_ring.count > 0) {
                blk_batch[n++] = g_blk_ring.buf[g_blk_ring.head];
                g_blk_ring.head = (g_blk_ring.head + 1) % BLK_RING_SIZE;
                g_blk_ring.count--;
            }
            pthread_mutex_unlock(&g_ring_mtx);
            if (n == 0) break;
            for (int i = 0; i < n; i++) {
                process_single_blk_event(&blk_batch[i]);
            }
        }
    } else {
        if (dr_bytes > 0 || dw_bytes > 0) {
            fallback_correlate_diskstats(dr_bytes, dw_bytes, active_disk, r_events, r_cnt, w_events, w_cnt);
        }
    }
}

static void *analyzer_thread(void *arg) {
    (void)arg;
    time_t last_zfs_poll = 0;

    while (!g_exit_flag) {
        drain_all_rings_once();
        flush_coalesce_buckets(0);

        time_t now = time(NULL);
        if (g_zfs_txg_enabled && now - last_zfs_poll >= 1) {
            last_zfs_poll = now;
            poll_zfs_txg_commits();
        }

        /* 检查磁盘是否进入静默/待机窗口 */
        int notify_idle = 0;
        time_t idle_for = 0;
        pthread_mutex_lock(&g_data_mtx);
        if (!g_stats.is_idle && g_idle_threshold > 0 &&
            (now - g_stats.last_io_ts) >= g_idle_threshold) {
            g_stats.is_idle = 1;
            g_stats.idle_enter_ts = g_stats.last_io_ts;
            idle_for = now - g_stats.last_io_ts;
            notify_idle = 1;
        }
        pthread_mutex_unlock(&g_data_mtx);
        if (notify_idle) emit_idle_transition(1, idle_for);

        /* 等待下一 tick 或立即响应退出/新数据 */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (long)ANALYZE_TICK_MS * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }

        pthread_mutex_lock(&g_ring_mtx);
        if (!g_exit_flag && g_fan_ring.count == 0 && g_blk_ring.count == 0 && g_wb_ring.count == 0) {
            pthread_cond_timedwait(&g_ring_cnd, &g_ring_mtx, &ts);
        }
        pthread_mutex_unlock(&g_ring_mtx);
    }

    /* 退出前做最后一次完整排空，确保零数据丢失 */
    drain_all_rings_once();
    flush_coalesce_buckets(1);
    return NULL;
}

/* ==================== 实时输出与详细日志写入 ==================== */
static void format_proc_chain(const coalesce_bucket_t *b, int use_utf8, char *out, size_t sz) {
    if (b->via_kthread[0]) {
        const char *arrow = use_utf8 ? "⇐" : "<=";
        if (b->confidence > 0 && b->confidence < 100) {
            snprintf(out, sz, "%.11s %s %.12s(%d)[%d%%]",
                     b->via_kthread, arrow, b->comm, (int)b->pid, b->confidence);
        } else {
            snprintf(out, sz, "%.12s %s %.14s(%d)",
                     b->via_kthread, arrow, b->comm, (int)b->pid);
        }
    } else if (b->pid > 0) {
        if (b->ppid > 1 && b->parent_comm[0] && strcmp(b->parent_comm, "?") != 0) {
            snprintf(out, sz, "%.14s(%d)<-%.10s", b->comm, (int)b->pid, b->parent_comm);
        } else {
            snprintf(out, sz, "%.20s(%d)", b->comm, (int)b->pid);
        }
    } else {
        snprintf(out, sz, "%.28s", b->comm);
    }
}

static void emit_realtime_bucket(const coalesce_bucket_t *b) {
    if (!b) return;
    struct tm tm;
    localtime_r(&b->last_ts.tv_sec, &tm);
    char tshort[32], tfull[40];
    strftime(tshort, sizeof(tshort), "%H:%M:%S", &tm);
    strftime(tfull, sizeof(tfull), "%Y-%m-%d %H:%M:%S", &tm);
    long ms = b->last_ts.tv_nsec / 1000000L;

    char sz_str[24];
    format_bytes(b->bytes, sz_str, sizeof(sz_str));

    char proc_col[64];
    format_proc_chain(b, !g_ascii_only, proc_col, sizeof(proc_col));

    char scope_col[32];
    snprintf(scope_col, sizeof(scope_col), "[%.18s]", b->scope[0] ? b->scope : "Host");

    char target_col[384];
    char short_p[160];
    shorten_path(b->path, short_p, 64);

    if (b->is_wakeup) {
        char idur[32];
        format_duration(b->idle_before, idur, sizeof(idur));
        if (g_is_cn) {
            snprintf(target_col, sizeof(target_col), "%s静默 %s 后唤醒 -> %s",
                     g_ascii_only ? "! " : "⚡ ", idur, short_p);
        } else {
            snprintf(target_col, sizeof(target_col), "%sWoke after %s idle -> %s",
                     g_ascii_only ? "! " : "⚡ ", idur, short_p);
        }
    } else if (b->extra_files > 0) {
        snprintf(target_col, sizeof(target_col), "%s (+%u %s)",
                 short_p, b->extra_files, g_is_cn ? "个文件" : "files");
    } else {
        safe_copy(target_col, short_p, sizeof(target_col));
    }

    pthread_mutex_lock(&g_io_mtx);

    /* 1. 屏幕实时输出 */
    if (!g_quiet && !g_daemon) {
        const char *tag = b->is_wakeup ? "WAKEUP!" : cat_tag(b->cat);
        const char *col = b->is_wakeup ? c_bred() : cat_color(b->cat);
        printf("%s%s.%03ld%s %s%-7s%s %-6s %9s %4llu  %-32s %s%-18s%s %s\n",
               c_dim(), tshort, ms, c_rst(),
               col, tag, c_rst(),
               b->disk,
               sz_str,
               (unsigned long long)b->ops,
               proc_col,
               c_cyn(), scope_col, c_rst(),
               target_col);
        fflush(stdout);
    }

    /* 2. 详细日志文件 (严格行刷新，避免缓冲丢失) */
    if (g_detail_fp) {
        if (g_detail_is_csv) {
            const char *rw = (b->cat == CAT_READ) ? "R" :
                             (b->cat == CAT_CACHE) ? "C" :
                             (b->cat == CAT_IOCTL || b->cat == CAT_PROBE) ? "P" : "W";
            fprintf(g_detail_fp, "%s.%03ld,%s,%s,%s,%llu,%llu,%d,",
                    tfull, ms,
                    b->is_wakeup ? "WAKEUP" : cat_tag(b->cat),
                    b->disk, rw,
                    (unsigned long long)b->bytes,
                    (unsigned long long)b->ops,
                    (int)b->pid);
            csv_write_field(g_detail_fp, b->comm);
            fprintf(g_detail_fp, ",%d,", (int)b->ppid);
            csv_write_field(g_detail_fp, b->parent_comm);
            fputc(',', g_detail_fp);
            csv_write_field(g_detail_fp, b->via_kthread);
            fprintf(g_detail_fp, ",%d,", b->confidence);
            csv_write_field(g_detail_fp, b->scope);
            fputc(',', g_detail_fp);
            csv_write_field(g_detail_fp, b->cmdline);
            fputc(',', g_detail_fp);
            csv_write_field(g_detail_fp, b->path);
            fprintf(g_detail_fp, ",%d,%ld\n", b->is_wakeup, (long)b->idle_before);
        } else {
            char proc_plain[64];
            format_proc_chain(b, 0, proc_plain, sizeof(proc_plain));
            fprintf(g_detail_fp, "%s.%03ld  %-7s  %-6s  %9s  %4llu ops  %-32s  %-18s  %s",
                    tfull, ms,
                    b->is_wakeup ? "WAKEUP!" : cat_tag(b->cat),
                    b->disk, sz_str, (unsigned long long)b->ops,
                    proc_plain, scope_col, b->path);
            if (b->extra_files > 0) fprintf(g_detail_fp, " (+%u files)", b->extra_files);
            if (b->is_wakeup) fprintf(g_detail_fp, " [WOKE after %lds idle]", (long)b->idle_before);
            if (b->cmdline[0] && strcmp(b->cmdline, b->comm) != 0) {
                fprintf(g_detail_fp, " | cmd=\"%s\"", b->cmdline);
            }
            fputc('\n', g_detail_fp);
        }
        fflush(g_detail_fp);
    }

    pthread_mutex_unlock(&g_io_mtx);
}

static void emit_idle_transition(int entering_idle, time_t idle_sec) {
    if (!entering_idle) return;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    struct tm tm;
    localtime_r(&now.tv_sec, &tm);
    char tshort[32], tfull[40], idur[32];
    strftime(tshort, sizeof(tshort), "%H:%M:%S", &tm);
    strftime(tfull, sizeof(tfull), "%Y-%m-%d %H:%M:%S", &tm);
    format_duration(idle_sec, idur, sizeof(idur));
    const char *dname = (g_disk_cnt > 0) ? g_disks[0].name : "disk";

    pthread_mutex_lock(&g_io_mtx);
    if (!g_quiet && !g_daemon) {
        if (g_is_cn) {
            printf("%s%s.%03ld%s %s%-7s%s %-6s  %s磁盘已静默 %s (进入休眠待机观察状态)%s\n",
                   c_dim(), tshort, now.tv_nsec / 1000000L, c_rst(),
                   c_bgrn(), "IDLE", c_rst(), dname, c_grn(), idur, c_rst());
        } else {
            printf("%s%s.%03ld%s %s%-7s%s %-6s  %sDisk quiet for %s (entered standby window)%s\n",
                   c_dim(), tshort, now.tv_nsec / 1000000L, c_rst(),
                   c_bgrn(), "IDLE", c_rst(), dname, c_grn(), idur, c_rst());
        }
        fflush(stdout);
    }
    if (g_detail_fp && !g_detail_is_csv) {
        fprintf(g_detail_fp, "%s.%03ld  IDLE     %-6s  Disk quiet for %s (standby window)\n",
                tfull, now.tv_nsec / 1000000L, dname, idur);
        fflush(g_detail_fp);
    }
    pthread_mutex_unlock(&g_io_mtx);
}

/* ==================== 排序比较函数 ==================== */
typedef struct {
    int idx;
    double score;
    uint64_t bytes;
} rank_item_t;

static int cmp_rank_desc(const void *a, const void *b) {
    const rank_item_t *ra = (const rank_item_t *)a;
    const rank_item_t *rb = (const rank_item_t *)b;
    if (rb->score > ra->score) return 1;
    if (rb->score < ra->score) return -1;
    if (rb->bytes > ra->bytes) return 1;
    if (rb->bytes < ra->bytes) return -1;
    return 0;
}

static double offender_impact_score(const offender_t *o) {
    return (double)o->write_bytes * 1.2 +
           (double)o->read_bytes * 0.6 +
           (double)(o->write_ops + o->read_ops) * 4096.0 +
           (double)o->sync_ops * 8192.0 +
           (double)o->ioctl_ops * 512.0 +
           (double)o->probe_ops * 64.0 +
           (double)o->wakeups * 1048576.0;
}

/* ==================== 核心完整诊断报告渲染器 (支持终端彩色 & 纯文本文件) ==================== */
static void render_full_report(FILE *out, int color, int use_utf8,
                               const char *exit_reason, int is_final) {
    if (!out) return;

    const char *RST  = color ? "\033[0m"    : "";
    const char *BOLD = color ? "\033[1m"    : "";
    const char *DIM  = color ? "\033[2m"    : "";
    const char *BRED = color ? "\033[1;31m" : "";
    const char *BGRN = color ? "\033[1;32m" : "";
    const char *YEL  = color ? "\033[33m"   : "";
    const char *BYEL = color ? "\033[1;33m" : "";
    const char *CYN  = color ? "\033[36m"   : "";
    const char *BCYN = color ? "\033[1;36m" : "";
    const char *BMAG = color ? "\033[1;35m" : "";

    const char *HR_HEAVY = use_utf8
        ? "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
        : "============================================================================================";
    const char *HR_LIGHT = use_utf8
        ? "────────────────────────────────────────────────────────────────────────────────────────────"
        : "--------------------------------------------------------------------------------------------";

    /* 在锁内拷贝快照，避免长时间持锁 */
    static offender_t snap_off[MAX_OFFENDERS];
    static path_stat_t snap_paths[MAX_PATHS];
    static wakeup_rec_t snap_wakes[MAX_WAKEUPS];
    static disk_info_t snap_disks[MAX_DISKS];
    char snap_safe_srcs[256];
    global_stats_t st;
    int off_cnt = 0, path_cnt = 0, wake_cnt = 0, d_cnt = 0;

    pthread_mutex_lock(&g_data_mtx);
    st = g_stats;
    safe_copy(snap_safe_srcs, g_safe_probe_sources, sizeof(snap_safe_srcs));
    off_cnt = g_offender_cnt;
    if (off_cnt > 0) memcpy(snap_off, g_offenders, (size_t)off_cnt * sizeof(offender_t));
    path_cnt = g_path_cnt;
    if (path_cnt > 0) memcpy(snap_paths, g_paths, (size_t)path_cnt * sizeof(path_stat_t));
    wake_cnt = g_wakeup_cnt;
    if (wake_cnt > 0) memcpy(snap_wakes, g_wakeups, (size_t)wake_cnt * sizeof(wakeup_rec_t));
    d_cnt = g_disk_cnt;
    if (d_cnt > 0) memcpy(snap_disks, g_disks, (size_t)d_cnt * sizeof(disk_info_t));
    pthread_mutex_unlock(&g_data_mtx);

    time_t now = time(NULL);
    time_t total_dur = (now > g_start_ts) ? (now - g_start_ts) : 1;

    /* 计算当前正在进行的静默时长 */
    time_t effective_idle = st.total_idle_sec;
    time_t effective_longest_idle = st.longest_idle_sec;
    if (st.is_idle && now > st.idle_enter_ts) {
        time_t cur_idle = now - st.idle_enter_ts;
        effective_idle += cur_idle;
        if (cur_idle > effective_longest_idle) effective_longest_idle = cur_idle;
    } else if (!st.is_idle && st.phys_w_ops == 0 && st.phys_r_ops == 0 &&
               st.swap_ops == 0 && st.sibling_ops == 0) {
        /* 全程零物理 I/O */
        effective_idle = total_dur;
        effective_longest_idle = total_dur;
    }
    if (effective_idle > total_dur) effective_idle = total_dur;
    double idle_pct = (double)effective_idle * 100.0 / (double)total_dur;

    /* 汇总 /proc/diskstats 物理真值 */
    uint64_t ds_w_bytes = 0, ds_r_bytes = 0, ds_w_ios = 0, ds_r_ios = 0;
    for (int i = 0; i < d_cnt; i++) {
        ds_w_bytes += snap_disks[i].total_w_bytes;
        ds_r_bytes += snap_disks[i].total_r_bytes;
        ds_w_ios   += snap_disks[i].total_w_ios;
        ds_r_ios   += snap_disks[i].total_r_ios;
    }

    /* 对嫌疑进程和热点路径排序 */
    static rank_item_t off_rank[MAX_OFFENDERS];
    int or_cnt = 0;
    double total_impact = 0.0;
    for (int i = 0; i < off_cnt; i++) {
        offender_t *o = &snap_off[i];
        if (!o->valid) continue;
        if (o->write_ops == 0 && o->read_ops == 0 && o->ioctl_ops == 0 &&
            o->probe_ops == 0 && o->wakeups == 0) continue;
        double sc = offender_impact_score(o);
        off_rank[or_cnt].idx = i;
        off_rank[or_cnt].score = sc;
        off_rank[or_cnt].bytes = o->write_bytes + o->read_bytes + o->ioctl_bytes;
        total_impact += sc;
        or_cnt++;
    }
    if (or_cnt > 1) qsort(off_rank, (size_t)or_cnt, sizeof(rank_item_t), cmp_rank_desc);

    static rank_item_t path_rank[MAX_PATHS];
    int pr_cnt = 0;
    for (int i = 0; i < path_cnt; i++) {
        path_stat_t *p = &snap_paths[i];
        if (!p->valid || (p->write_ops == 0 && p->read_ops == 0)) continue;
        path_rank[pr_cnt].idx = i;
        path_rank[pr_cnt].bytes = p->write_bytes + p->read_bytes;
        path_rank[pr_cnt].score = (double)p->write_bytes * 1.2 + (double)p->read_bytes * 0.6 +
                                  (double)(p->write_ops + p->read_ops) * 4096.0;
        pr_cnt++;
    }
    if (pr_cnt > 1) qsort(path_rank, (size_t)pr_cnt, sizeof(rank_item_t), cmp_rank_desc);

    /* 格式化时间字符串 */
    char t_start[32], t_end[32], dur_str[32], idle_str[32], max_idle_str[32];
    struct tm tm_s, tm_e;
    localtime_r(&g_start_ts, &tm_s);
    localtime_r(&now, &tm_e);
    strftime(t_start, sizeof(t_start), "%Y-%m-%d %H:%M:%S", &tm_s);
    strftime(t_end, sizeof(t_end), "%Y-%m-%d %H:%M:%S", &tm_e);
    format_duration(total_dur, dur_str, sizeof(dur_str));
    format_duration(effective_idle, idle_str, sizeof(idle_str));
    format_duration(effective_longest_idle, max_idle_str, sizeof(max_idle_str));

    /* ==================== 标题头 ==================== */
    fprintf(out, "\n%s%s%s\n", BCYN, HR_HEAVY, RST);
    if (g_is_cn) {
        fprintf(out, "%s  IOWATCH v%s  |  %s%s\n",
                BOLD, VERSION,
                is_final ? "最终物理磁盘 I/O 与休眠根因诊断报告" : "实时阶段诊断快照报告",
                RST);
    } else {
        fprintf(out, "%s  IOWATCH v%s  |  %s%s\n",
                BOLD, VERSION,
                is_final ? "Final Physical Disk I/O & Wakeup Root-Cause Report" : "Live Diagnostic Summary Snapshot",
                RST);
    }
    fprintf(out, "%s%s%s\n", BCYN, HR_HEAVY, RST);

    fprintf(out, "  %-16s %s  (%s | %s)\n",
            g_is_cn ? "监控挂载点:" : "Mount Point:",
            g_mnt_point, g_fs_name, g_mnt_opts);
    fprintf(out, "  %-16s %s  [%s]\n",
            g_is_cn ? "目标物理磁盘:" : "Physical Disks:",
            g_disk_list_str,
            g_any_hdd ? (g_is_cn ? "含机械硬盘 HDD" : "HDD / Rotational") : "SSD / NVMe");
    fprintf(out, "  %-16s %s  ->  %s  (%s)\n",
            g_is_cn ? "监控时间范围:" : "Time Window:",
            t_start, t_end, dur_str);
    fprintf(out, "  %-16s %s\n",
            g_is_cn ? "结束/触发原因:" : "Exit / Trigger:",
            exit_reason ? exit_reason : "-");

    /* ==================== 1. 磁盘 I/O 总览与休眠健康度 ==================== */
    fprintf(out, "\n%s%s 1. %s%s\n", BOLD, BCYN,
            g_is_cn ? "物理磁盘 I/O 总览与休眠健康度" : "Physical Disk I/O Overview & Sleep Health", RST);
    fprintf(out, "%s%s%s\n", DIM, HR_LIGHT, RST);

    char w_str[24], r_str[24], dsw_str[24], dsr_str[24], g_str[24], sib_str[24], swp_str[24], ioc_str[24];
    format_bytes(st.phys_w_bytes, w_str, sizeof(w_str));
    format_bytes(st.phys_r_bytes, r_str, sizeof(r_str));
    format_bytes(ds_w_bytes, dsw_str, sizeof(dsw_str));
    format_bytes(ds_r_bytes, dsr_str, sizeof(dsr_str));
    format_bytes(st.ghost_bytes, g_str, sizeof(g_str));
    format_bytes(st.sibling_bytes, sib_str, sizeof(sib_str));
    format_bytes(st.swap_bytes, swp_str, sizeof(swp_str));
    format_bytes(st.ioctl_bytes, ioc_str, sizeof(ioc_str));

    if (g_is_cn) {
        fprintf(out, "  diskstats 物理真值 : 写入 %s%s%s (%llu IOs)  |  读取 %s%s%s (%llu IOs)\n",
                BMAG, dsw_str, RST, (unsigned long long)ds_w_ios,
                BCYN, dsr_str, RST, (unsigned long long)ds_r_ios);
        fprintf(out, "  数据读写归因       : 写入 %s (%llu ops)  |  读取 %s (%llu ops)  |  Sync/Flush: %llu  |  元数据/Atime: %llu/%llu\n",
                w_str, (unsigned long long)st.phys_w_ops,
                r_str, (unsigned long long)st.phys_r_ops,
                (unsigned long long)st.sync_ops,
                (unsigned long long)st.meta_ops, (unsigned long long)st.atime_ops);
        fprintf(out, "  控制与缓存过滤     : 已过滤休眠安全探测: %llu (%s)  |  无保护 SMART/IOCTL: %llu (%s)  |  页缓存命中: %llu\n",
                (unsigned long long)st.probe_ops,
                snap_safe_srcs[0] ? snap_safe_srcs : "hdparm -C / smartctl -n standby",
                (unsigned long long)st.ioctl_ops, ioc_str,
                (unsigned long long)st.cache_hits);
        fprintf(out, "  异常通道统计       : 幽灵/未归因: %llu (%s)  |  兄弟分区: %llu (%s)  |  Swap: %llu (%s)\n",
                (unsigned long long)st.ghost_ops, g_str,
                (unsigned long long)st.sibling_ops, sib_str,
                (unsigned long long)st.swap_ops, swp_str);
        fprintf(out, "  休眠健康指标       : 数据静默占比 %s%.1f%%%s (%s / %s)  |  最长连续静默: %s  |  唤醒次数: %s%llu%s",
                (idle_pct >= 80.0) ? BGRN : ((idle_pct >= 40.0) ? BYEL : BRED),
                idle_pct, RST, idle_str, dur_str, max_idle_str,
                (st.total_wakeups > 0) ? BRED : BGRN, (unsigned long long)st.total_wakeups, RST);
    } else {
        fprintf(out, "  Diskstats Truth    : Write %s%s%s (%llu IOs)  |  Read %s%s%s (%llu IOs)\n",
                BMAG, dsw_str, RST, (unsigned long long)ds_w_ios,
                BCYN, dsr_str, RST, (unsigned long long)ds_r_ios);
        fprintf(out, "  Data I/O Breakdown : Write %s (%llu ops)  |  Read %s (%llu ops)  |  Sync/Flush: %llu  |  Meta/Atime: %llu/%llu\n",
                w_str, (unsigned long long)st.phys_w_ops,
                r_str, (unsigned long long)st.phys_r_ops,
                (unsigned long long)st.sync_ops,
                (unsigned long long)st.meta_ops, (unsigned long long)st.atime_ops);
        fprintf(out, "  Filtered / Control : Sleep-Safe Probes: %llu (%s)  |  Unsafe IOCTL: %llu (%s)  |  PageCache: %llu\n",
                (unsigned long long)st.probe_ops,
                snap_safe_srcs[0] ? snap_safe_srcs : "hdparm -C / smartctl -n standby",
                (unsigned long long)st.ioctl_ops, ioc_str,
                (unsigned long long)st.cache_hits);
        fprintf(out, "  Special Activity   : Ghost: %llu (%s)  |  Sibling: %llu (%s)  |  Swap: %llu (%s)\n",
                (unsigned long long)st.ghost_ops, g_str,
                (unsigned long long)st.sibling_ops, sib_str,
                (unsigned long long)st.swap_ops, swp_str);
        fprintf(out, "  Sleep Health       : Data Quiet %s%.1f%%%s (%s / %s)  |  Longest Quiet: %s  |  Wakeups: %s%llu%s",
                (idle_pct >= 80.0) ? BGRN : ((idle_pct >= 40.0) ? BYEL : BRED),
                idle_pct, RST, idle_str, dur_str, max_idle_str,
                (st.total_wakeups > 0) ? BRED : BGRN, (unsigned long long)st.total_wakeups, RST);
    }
    if (st.total_wakeups > 0) {
        char mtbw[32];
        format_duration((time_t)(total_dur / (time_t)st.total_wakeups), mtbw, sizeof(mtbw));
        fprintf(out, "  (%s %s)\n", g_is_cn ? "平均间隔" : "MTBW", mtbw);
    } else {
        fprintf(out, "\n");
    }

    uint64_t total_drops = __atomic_load_n(&g_stats.dropped_fan, __ATOMIC_RELAXED) +
                           __atomic_load_n(&g_stats.dropped_blk, __ATOMIC_RELAXED) +
                           __atomic_load_n(&g_stats.dropped_wb, __ATOMIC_RELAXED);
    if (total_drops > 0) {
        fprintf(out, "  %s%s: fan=%llu, blk=%llu, wb=%llu%s\n",
                YEL,
                g_is_cn ? "注意: 突发流量期间环形缓冲区丢弃事件数" : "Note: Ring buffer drops during peak burst",
                (unsigned long long)__atomic_load_n(&g_stats.dropped_fan, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&g_stats.dropped_blk, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&g_stats.dropped_wb, __ATOMIC_RELAXED),
                RST);
    }

    /* ==================== 2. 核心问题结论 (TL;DR) ==================== */
    fprintf(out, "\n%s%s 2. %s%s\n", BOLD, BCYN,
            g_is_cn ? "核心问题结论 (TL;DR)" : "Root-Cause Executive Summary (TL;DR)", RST);
    fprintf(out, "%s%s%s\n", DIM, HR_LIGHT, RST);

    uint64_t total_phys_ops = st.phys_w_ops + st.phys_r_ops;
    if (total_phys_ops == 0 && st.ioctl_ops == 0 && ds_w_bytes == 0 && ds_r_bytes == 0) {
        if (g_is_cn) {
            fprintf(out, "  %s[正常/可休眠]%s 在 %s 监控期间，底层物理磁盘 (%s) 实现了 0 字节数据读写，无任何阻断休眠的 I/O！\n",
                    BGRN, RST, dur_str, g_disk_list_str);
            if (st.probe_ops > 0) {
                fprintf(out, "                已自动排除 %llu 次不唤醒硬盘的休眠安全探测 (%s)，未计入嫌疑排名。\n",
                        (unsigned long long)st.probe_ops,
                        snap_safe_srcs[0] ? snap_safe_srcs : "hdparm -C / smartctl -n standby");
            }
            if (st.cache_hits > 0) {
                fprintf(out, "                期间发生的 %llu 次文件访问全部命中内存页缓存 (Page Cache)，未触碰磁盘。\n",
                        (unsigned long long)st.cache_hits);
            }
        } else {
            fprintf(out, "  %s[CLEAN]%s Zero disk-waking physical I/O occurred on (%s) during %s.\n",
                    BGRN, RST, g_disk_list_str, dur_str);
            if (st.probe_ops > 0) {
                fprintf(out, "          Auto-excluded %llu sleep-safe probes (%s) from suspect ranking (use --show-probes to view).\n",
                        (unsigned long long)st.probe_ops,
                        snap_safe_srcs[0] ? snap_safe_srcs : "hdparm -C / smartctl -n standby");
            }
            if (st.cache_hits > 0) {
                fprintf(out, "          All %llu file accesses were served from RAM Page Cache without touching disk.\n",
                        (unsigned long long)st.cache_hits);
            }
        }
    } else if (or_cnt > 0) {
        offender_t *top1 = &snap_off[off_rank[0].idx];
        double pct1 = (total_impact > 0.0) ? (off_rank[0].score * 100.0 / total_impact) : 100.0;
        char t1_b[24], t1_cad[24];
        format_bytes(top1->write_bytes + top1->read_bytes, t1_b, sizeof(t1_b));
        format_cadence(top1, t1_cad, sizeof(t1_cad));

        if (g_is_cn) {
            fprintf(out, "  %s[首要根因]%s %s%s%s [%s] 占综合磁盘影响权重 %s%.1f%%%s (总量 %s, 写 %llu / 读 %llu 次, 唤醒 %llu 次, 节奏: %s)\n",
                    BRED, RST, BOLD, top1->comm, RST, top1->scope,
                    BYEL, pct1, RST, t1_b,
                    (unsigned long long)top1->write_ops, (unsigned long long)top1->read_ops,
                    (unsigned long long)top1->wakeups, t1_cad);
            if (top1->cmdline[0] && strcmp(top1->cmdline, top1->comm) != 0)
                fprintf(out, "             完整命令: %s\n", top1->cmdline);
            if (top1->top_paths[0][0])
                fprintf(out, "             核心文件: %s\n", top1->top_paths[0]);
        } else {
            fprintf(out, "  %s[PRIMARY]%s  %s%s%s [%s] accounts for %s%.1f%%%s of disk impact (%s total, %llu W / %llu R ops, %llu wakeups, cadence: %s)\n",
                    BRED, RST, BOLD, top1->comm, RST, top1->scope,
                    BYEL, pct1, RST, t1_b,
                    (unsigned long long)top1->write_ops, (unsigned long long)top1->read_ops,
                    (unsigned long long)top1->wakeups, t1_cad);
            if (top1->cmdline[0] && strcmp(top1->cmdline, top1->comm) != 0)
                fprintf(out, "             Command : %s\n", top1->cmdline);
            if (top1->top_paths[0][0])
                fprintf(out, "             Hot File: %s\n", top1->top_paths[0]);
        }

        if (or_cnt >= 2) {
            offender_t *top2 = &snap_off[off_rank[1].idx];
            double pct2 = (total_impact > 0.0) ? (off_rank[1].score * 100.0 / total_impact) : 0.0;
            if (pct2 >= 12.0) {
                char t2_b[24], t2_cad[24];
                format_bytes(top2->write_bytes + top2->read_bytes, t2_b, sizeof(t2_b));
                format_cadence(top2, t2_cad, sizeof(t2_cad));
                if (g_is_cn) {
                    fprintf(out, "  %s[次要因素]%s %s [%s] 占 %.1f%% (总量 %s, 唤醒 %llu 次, 节奏: %s)\n",
                            BYEL, RST, top2->comm, top2->scope, pct2, t2_b,
                            (unsigned long long)top2->wakeups, t2_cad);
                } else {
                    fprintf(out, "  %s[SECOND]%s   %s [%s] accounts for %.1f%% (%s total, %llu wakeups, cadence: %s)\n",
                            BYEL, RST, top2->comm, top2->scope, pct2, t2_b,
                            (unsigned long long)top2->wakeups, t2_cad);
                }
            }
        }
        if (st.swap_ops > 0) {
            fprintf(out, "  %s[%s]%s %s (%llu ops, %s)\n",
                    BRED, g_is_cn ? "Swap告警" : "SWAP", RST,
                    g_is_cn ? "监控磁盘上的交换分区发生真实换页，直接阻止磁盘休眠"
                            : "Active swap I/O on monitored disk directly blocks spindown",
                    (unsigned long long)st.swap_ops, swp_str);
        }
        if (st.sibling_ops > 0) {
            fprintf(out, "  %s[%s]%s %s (%llu ops, %s)\n",
                    BYEL, g_is_cn ? "兄弟分区" : "SIBLING", RST,
                    g_is_cn ? "同块物理盘上的其它分区产生 I/O，仅优化当前挂载点无法让整盘休眠"
                            : "Other partitions on the same physical disk generated I/O",
                    (unsigned long long)st.sibling_ops, sib_str);
        }
    } else if (ds_w_bytes > 0 || ds_r_bytes > 0) {
        fprintf(out, "  %s[%s]%s %s\n",
                BYEL, g_is_cn ? "底层活动" : "RAW I/O", RST,
                g_is_cn ? "diskstats 检测到物理读写但未被文件层/块层过滤捕获，请检查 RAID 校验、SMART 轮询或未挂载分区。"
                        : "diskstats observed physical I/O without tracked events; check RAID scrub, SMART polling, or raw device access.");
    }

    /* ==================== 3. 嫌疑进程 / 容器综合排名 ==================== */
    fprintf(out, "\n%s%s 3. %s%s\n", BOLD, BCYN,
            g_is_cn ? "嫌疑进程 / 容器综合排名 (按物理 I/O 与唤醒影响排序)"
                    : "Top Offending Processes & Containers (Ranked by Physical Impact)", RST);
    fprintf(out, "%s%s%s\n", DIM, HR_LIGHT, RST);

    if (or_cnt == 0) {
        fprintf(out, "  %s%s%s\n", DIM, g_is_cn ? "(无物理磁盘 I/O 进程记录)" : "(No processes caused physical disk I/O)", RST);
    } else {
        fprintf(out, "  %s%-3s %-18s %-17s %9s %9s %7s %6s %4s %-7s %s%s\n",
                BOLD, "#", "PROCESS", "SCOPE", "WRITE", "READ", "IOCTL", "OPS", "WAKE", "CADENCE", "IMPACT", RST);
        int limit = (or_cnt < 15) ? or_cnt : 15;
        for (int i = 0; i < limit; i++) {
            offender_t *o = &snap_off[off_rank[i].idx];
            char wb[20], rb[20], ib[20], cad[20], bar[64], pname[48];
            format_bytes(o->write_bytes, wb, sizeof(wb));
            format_bytes(o->read_bytes, rb, sizeof(rb));
            if (o->ioctl_ops > 0) format_bytes(o->ioctl_bytes, ib, sizeof(ib));
            else if (o->probe_ops > 0) safe_copy(ib, "0B/prb", sizeof(ib));
            else safe_copy(ib, "-", sizeof(ib));
            format_cadence(o, cad, sizeof(cad));
            double pct = (total_impact > 0.0) ? (off_rank[i].score * 100.0 / total_impact) : 0.0;
            render_bar(pct, 10, use_utf8, bar, sizeof(bar));

            if (o->pid_changes > 1) {
                snprintf(pname, sizeof(pname), "%.12s(x%llu)", o->comm, (unsigned long long)o->pid_changes);
            } else if (o->last_pid > 0) {
                snprintf(pname, sizeof(pname), "%.11s(%d)", o->comm, (int)o->last_pid);
            } else {
                safe_copy(pname, o->comm, sizeof(pname));
            }

            const char *row_col = (i == 0 && pct >= 30.0) ? BRED : ((i < 3) ? BYEL : RST);
            uint64_t all_ops = o->write_ops + o->read_ops + o->ioctl_ops + o->probe_ops;
            fprintf(out, "  %s%-3d%s %-18.18s %s%-17.17s%s %9s %9s %7s %6llu %4llu %-7s %s%s%s %5.1f%%\n",
                    row_col, i + 1, RST,
                    pname,
                    CYN, o->scope, RST,
                    wb, rb, ib,
                    (unsigned long long)all_ops,
                    (unsigned long long)o->wakeups,
                    cad,
                    row_col, bar, RST, pct);

            /* 为前 5 名附带展示完整 cmdline 与最热文件，极大提升定位效率 */
            if (i < 5) {
                int show_cmd = (o->cmdline[0] && strcmp(o->cmdline, o->comm) != 0);
                int show_path = (o->top_paths[0][0] != '\0');
                if (show_cmd || show_path) {
                    fprintf(out, "      %s%s", DIM, use_utf8 ? "└─ " : "`- ");
                    if (show_cmd) fprintf(out, "cmd: %.60s", o->cmdline);
                    if (show_cmd && show_path) fprintf(out, "  |  ");
                    if (show_path) {
                        char sp[80];
                        shorten_path(o->top_paths[0], sp, 56);
                        fprintf(out, "file: %s", sp);
                    }
                    fprintf(out, "%s\n", RST);
                }
            }
        }
    }

    /* ==================== 4. 热点文件排名 ==================== */
    fprintf(out, "\n%s%s 4. %s%s\n", BOLD, BCYN,
            g_is_cn ? "热点文件 Top 10 (按实际物理 I/O)" : "Top 10 Hotspot Files (Physical I/O)", RST);
    fprintf(out, "%s%s%s\n", DIM, HR_LIGHT, RST);

    if (pr_cnt == 0) {
        fprintf(out, "  %s%s%s\n", DIM, g_is_cn ? "(无关联到具体文件路径的物理 I/O)" : "(No file-level physical I/O recorded)", RST);
    } else {
        fprintf(out, "  %s%-3s %9s %9s %6s %-16s %s%s\n",
                BOLD, "#", "WRITE", "READ", "OPS", "PROCESS", "PATH", RST);
        int plim = (pr_cnt < 10) ? pr_cnt : 10;
        for (int i = 0; i < plim; i++) {
            path_stat_t *p = &snap_paths[path_rank[i].idx];
            char wb[20], rb[20];
            format_bytes(p->write_bytes, wb, sizeof(wb));
            format_bytes(p->read_bytes, rb, sizeof(rb));
            fprintf(out, "  %-3d %9s %9s %6llu %-16.16s %s\n",
                    i + 1, wb, rb,
                    (unsigned long long)(p->write_ops + p->read_ops),
                    p->main_comm[0] ? p->main_comm : "?",
                    p->path);
        }
    }

    /* ==================== 5. 磁盘唤醒时间线 ==================== */
    if (wake_cnt > 0) {
        fprintf(out, "\n%s%s 5. %s%s\n", BOLD, BCYN,
                g_is_cn ? "磁盘唤醒时间线 (最近 15 次唤醒记录)" : "Disk Wakeup Timeline (Latest 15 Events)", RST);
        fprintf(out, "%s%s%s\n", DIM, HR_LIGHT, RST);

        int start_idx = (wake_cnt > 15) ? (wake_cnt - 15) : 0;
        for (int i = start_idx; i < wake_cnt; i++) {
            wakeup_rec_t *w = &snap_wakes[i];
            struct tm wtm;
            localtime_r(&w->ts.tv_sec, &wtm);
            char wt[32], idur[24], bsz[20], sp[64];
            strftime(wt, sizeof(wt), "%H:%M:%S", &wtm);
            format_duration(w->idle_sec, idur, sizeof(idur));
            format_bytes(w->bytes, bsz, sizeof(bsz));
            shorten_path(w->path, sp, 48);

            if (w->via_kthread[0]) {
                fprintf(out, "  %s%s%s  %-5s %s%-7s%s %8s  %s %-8s  %s %s %s(%d)[%d%%] [%s]  %s\n",
                        DIM, wt, RST, w->disk, BRED, cat_tag(w->cat), RST, bsz,
                        g_is_cn ? "静默" : "idle", idur,
                        w->via_kthread, use_utf8 ? "⇐" : "<=", w->culprit_comm, (int)w->culprit_pid,
                        w->confidence, w->scope, sp);
            } else {
                fprintf(out, "  %s%s%s  %-5s %s%-7s%s %8s  %s %-8s  %s(%d) [%s]  %s\n",
                        DIM, wt, RST, w->disk, BRED, cat_tag(w->cat), RST, bsz,
                        g_is_cn ? "静默" : "idle", idur,
                        w->culprit_comm, (int)w->culprit_pid, w->scope, sp);
            }
        }
    }

    /* ==================== 6. 智能诊断与落地优化建议 ==================== */
    fprintf(out, "\n%s%s %d. %s%s\n", BOLD, BCYN,
            (wake_cnt > 0) ? 6 : 5,
            g_is_cn ? "智能诊断与落地优化建议" : "Actionable Diagnostics & Recommendations", RST);
    fprintf(out, "%s%s%s\n", DIM, HR_LIGHT, RST);

    int advice_cnt = 0;

    /* 建议 1: 周期性唤醒元凶检测 */
    for (int i = 0; i < or_cnt && i < 5; i++) {
        offender_t *o = &snap_off[off_rank[i].idx];
        if (!o->is_kthread && o->burst_count >= 3 && (o->wakeups > 0 || (g_any_hdd && o->write_ops >= 3))) {
            double avg = o->burst_gap_sum / (double)(o->burst_count - 1);
            if (avg >= 3.0 && avg <= 900.0) {
                char cad[24];
                format_cadence(o, cad, sizeof(cad));
                if (g_is_cn) {
                    fprintf(out, "  %s[HIGH]%s 检测到周期性写盘/唤醒任务: %s%s%s [%s] 平均每 %s 触发一次 (共 %llu 轮, 唤醒 %llu 次)。\n"
                                 "         建议: 检查其定时任务/健康检查/采集频率，或将其状态/缓存目录迁移至 SSD/tmpfs。\n",
                            BRED, RST, BOLD, o->comm, RST, o->scope, cad,
                            (unsigned long long)o->burst_count, (unsigned long long)o->wakeups);
                } else {
                    fprintf(out, "  %s[HIGH]%s Periodic disk activity detected: %s%s%s [%s] fires every %s (%llu bursts, %llu wakeups).\n"
                                 "         Action: Lower polling/cron frequency or move its state/cache directory to SSD/tmpfs.\n",
                            BRED, RST, BOLD, o->comm, RST, o->scope, cad,
                            (unsigned long long)o->burst_count, (unsigned long long)o->wakeups);
                }
                advice_cnt++;
                break;
            }
        }
    }

    /* 建议 2: Swap 在被监控磁盘上 */
    if (g_swap_on_disk) {
        const char *sev = (st.swap_ops > 0) ? BRED : BYEL;
        const char *lvl = (st.swap_ops > 0) ? "HIGH" : "MED ";
        if (g_is_cn) {
            fprintf(out, "  %s[%s]%s 交换分区 (%s) 位于被监控物理磁盘上 (期间 Swap IO: %llu 次)。\n"
                         "         建议: 将 Swap 迁至 SSD，或调低换页倾向: sudo sysctl -w vm.swappiness=1\n",
                    sev, lvl, RST, g_swap_devs, (unsigned long long)st.swap_ops);
        } else {
            fprintf(out, "  %s[%s]%s Swap device (%s) resides on the monitored disk (%llu swap ops observed).\n"
                         "         Action: Relocate swap to SSD or reduce aggressiveness: sudo sysctl -w vm.swappiness=1\n",
                    sev, lvl, RST, g_swap_devs, (unsigned long long)st.swap_ops);
        }
        advice_cnt++;
    }

    /* 建议 3: 同盘兄弟分区干扰 */
    if (st.sibling_ops > 0) {
        if (g_is_cn) {
            fprintf(out, "  %s[HIGH]%s 同块物理磁盘的其他兄弟分区产生了 %llu 次 I/O (%s)，导致整盘无法休眠。\n"
                         "         建议: 同步检查并优化同一磁盘的其他挂载点分区。\n",
                    BRED, RST, (unsigned long long)st.sibling_ops, sib_str);
        } else {
            fprintf(out, "  %s[HIGH]%s Sibling partition(s) on the same physical disk generated %llu ops (%s).\n"
                         "         Action: Audit other partitions on this disk; optimizing only %s will not let the disk spin down.\n",
                    BRED, RST, (unsigned long long)st.sibling_ops, sib_str, g_mnt_point);
        }
        advice_cnt++;
    }

    /* 建议 4: 容器工作负载在 HDD 上 */
    if (g_any_hdd) {
        char ct_names[256] = {0};
        int ct_hits = 0;
        for (int i = 0; i < or_cnt && i < 10; i++) {
            offender_t *o = &snap_off[off_rank[i].idx];
            if (o->is_container && o->write_ops > 0) {
                if (strstr(ct_names, o->scope) == NULL) {
                    if (ct_hits > 0) strncat(ct_names, ", ", sizeof(ct_names) - strlen(ct_names) - 1);
                    strncat(ct_names, o->scope, sizeof(ct_names) - strlen(ct_names) - 1);
                    ct_hits++;
                }
            }
        }
        if (ct_hits > 0) {
            if (g_is_cn) {
                fprintf(out, "  %s[MED ]%s 检测到机械硬盘(HDD)存在容器写入活动: %s。\n"
                             "         建议: 将容器配置/数据库卷及 Docker data-root 迁移至 SSD，HDD 仅保留冷数据媒体库。\n",
                        BYEL, RST, ct_names);
            } else {
                fprintf(out, "  %s[MED ]%s Container write workload detected on HDD: %s.\n"
                             "         Action: Move container config/DB volumes and Docker data-root to SSD; keep HDD for cold media.\n",
                        BYEL, RST, ct_names);
            }
            advice_cnt++;
        }
    }

    /* 建议 5: 数据库 / SQLite WAL 频繁落盘 */
    int db_found = 0;
    char db_hint[320] = {0};
    for (int i = 0; i < or_cnt && i < 10 && !db_found; i++) {
        offender_t *o = &snap_off[off_rank[i].idx];
        if (o->write_ops > 0 && is_db_workload(o->comm, o->top_paths[0])) {
            db_found = 1;
            snprintf(db_hint, sizeof(db_hint), "%s (%.240s)", o->comm,
                     o->top_paths[0][0] ? o->top_paths[0] : o->scope);
        }
    }
    if (!db_found) {
        for (int i = 0; i < pr_cnt && i < 10; i++) {
            path_stat_t *p = &snap_paths[path_rank[i].idx];
            if (p->write_ops > 0 && is_db_workload(p->main_comm, p->path)) {
                db_found = 1;
                safe_copy(db_hint, p->path, sizeof(db_hint));
                break;
            }
        }
    }
    if (db_found) {
        if (g_is_cn) {
            fprintf(out, "  %s[MED ]%s 检测到数据库/WAL 写入负载: %s。\n"
                         "         建议: 将数据库文件移至 SSD，或在可接受范围内调整 checkpoint/fsync 间隔。\n",
                    BYEL, RST, db_hint);
        } else {
            fprintf(out, "  %s[MED ]%s Database/WAL write activity detected: %s.\n"
                         "         Action: Relocate DB/WAL files to SSD or tune WAL checkpoint/sync intervals.\n",
                    BYEL, RST, db_hint);
        }
        advice_cnt++;
    }

    /* 建议 6: 缺少 noatime 挂载选项且有元数据/访问时间写 */
    if (!g_has_noatime && (st.atime_ops > 0 || st.meta_ops > 0 || (st.cache_hits > 20 && st.phys_w_ops > 0))) {
        if (g_is_cn) {
            fprintf(out, "  %s[TIP ]%s 挂载点未启用 noatime (当前: %s)，且存在元数据/atime 写入 (%llu/%llu)。\n"
                         "         建议: 在 /etc/fstab 中添加 noatime，或立即执行: sudo mount -o remount,noatime %s\n",
                    CYN, RST, g_mnt_opts, (unsigned long long)st.meta_ops, (unsigned long long)st.atime_ops, g_mnt_point);
        } else {
            fprintf(out, "  %s[TIP ]%s Mount lacks 'noatime' (current: %s) with metadata/atime writes (%llu/%llu).\n"
                         "         Action: Add 'noatime' in /etc/fstab or run: sudo mount -o remount,noatime %s\n",
                    CYN, RST, g_mnt_opts, (unsigned long long)st.meta_ops, (unsigned long long)st.atime_ops, g_mnt_point);
        }
        advice_cnt++;
    }

    /* 建议 7: EXT4 jbd2 频繁提交 */
    if (g_fs_type == FS_EXT4 && st.jbd2_ops >= 5 && g_ext4_commit <= 5) {
        if (g_is_cn) {
            fprintf(out, "  %s[TIP ]%s EXT4 日志线程 jbd2 活跃 (%llu 次)，当前 commit=%ds 较短。\n"
                         "         建议: 若有 UPS 供电保护，可在 fstab 中调整为 commit=60 以大幅合并日志刷盘。\n",
                    CYN, RST, (unsigned long long)st.jbd2_ops, g_ext4_commit);
        } else {
            fprintf(out, "  %s[TIP ]%s Frequent EXT4 jbd2 journal commits (%llu ops) with commit=%ds.\n"
                         "         Action: Consider 'commit=60' in /etc/fstab (recommended with UPS) to coalesce journal syncs.\n",
                    CYN, RST, (unsigned long long)st.jbd2_ops, g_ext4_commit);
        }
        advice_cnt++;
    }

    /* 建议 8: ZFS 优化提示 */
    if (g_fs_type == FS_ZFS && st.phys_w_ops > 0 && g_any_hdd) {
        if (g_is_cn) {
            fprintf(out, "  %s[TIP ]%s ZFS 池 '%s' 在 HDD 上产生写入 (TXG 提交: %llu 次)。\n"
                         "         建议: 关闭 atime (zfs set atime=off %s)，或调大 zfs_txg_timeout / 将频繁小文件数据集迁至 SSD。\n",
                    CYN, RST, g_zfs_pool, (unsigned long long)st.zfs_txg_commits, g_mnt_source);
        } else {
            fprintf(out, "  %s[TIP ]%s ZFS pool '%s' writes on HDD (%llu TXG commits).\n"
                         "         Action: Disable atime (zfs set atime=off %s), tune zfs_txg_timeout, or move hot datasets to SSD.\n",
                    CYN, RST, g_zfs_pool, (unsigned long long)st.zfs_txg_commits, g_mnt_source);
        }
        advice_cnt++;
    }

    /* 建议 9: 日志守护进程写入 */
    int log_daemon = 0;
    for (int i = 0; i < or_cnt && i < 10; i++) {
        offender_t *o = &snap_off[off_rank[i].idx];
        if (o->write_ops > 0 && is_log_daemon_comm(o->comm)) { log_daemon = 1; break; }
    }
    if (log_daemon) {
        if (g_is_cn) {
            fprintf(out, "  %s[TIP ]%s 检测到系统日志服务持续写盘 (syslog/journald)。\n"
                         "         建议: 使用 log2ram、设置 journald Storage=volatile，或将 /var/log 移至 SSD。\n",
                    CYN, RST);
        } else {
            fprintf(out, "  %s[TIP ]%s System logging daemon is writing to monitored disk.\n"
                         "         Action: Use log2ram, set journald Storage=volatile, or move /var/log to SSD.\n",
                    CYN, RST);
        }
        advice_cnt++;
    }

    /* 建议 10: SMART / hdparm 高频透传轮询检测 */
    if (st.ioctl_ops >= 4 && g_any_hdd) {
        char pollers[256] = {0};
        int pcnt = 0;
        for (int i = 0; i < or_cnt && i < 10; i++) {
            offender_t *o = &snap_off[off_rank[i].idx];
            if (o->ioctl_ops > 0) {
                char item[160];
                snprintf(item, sizeof(item), "%s[%s]", o->comm, o->scope);
                if (strstr(pollers, item) == NULL) {
                    if (pcnt > 0) strncat(pollers, ", ", sizeof(pollers) - strlen(pollers) - 1);
                    strncat(pollers, item, sizeof(pollers) - strlen(pollers) - 1);
                    pcnt++;
                }
            }
        }
        if (g_is_cn) {
            fprintf(out, "  %s[MED ]%s 检测到高频 SMART/IOCTL 设备透传轮询 (%llu 次, %s)%s%s。\n"
                         "         说明: hdparm -C (0B 0xE5) 通常不唤醒硬盘；但 smartctl 读取 SMART 寄存器若未带 '-n standby'，\n"
                         "               部分机械盘(如部分希捷/西数/东芝固件)会因此重置空闲计时器或被唤醒！\n"
                         "         建议: 检查对应监控服务配置，拉大温度/SMART 轮询间隔，并确保启用 '-n standby'。\n",
                    BYEL, RST, (unsigned long long)st.ioctl_ops, ioc_str,
                    pcnt > 0 ? ": " : "", pcnt > 0 ? pollers : "");
        } else {
            fprintf(out, "  %s[MED ]%s Frequent SMART/IOCTL passthrough polling detected (%llu ops, %s)%s%s.\n"
                         "         Note: 0B power checks (hdparm -C / 0xE5) do not wake drives, but SMART reads without '-n standby'\n"
                         "               can reset drive idle timers or wake certain HDD models!\n"
                         "         Action: Increase SMART/temperature polling interval and ensure '-n standby' is enabled.\n",
                    BYEL, RST, (unsigned long long)st.ioctl_ops, ioc_str,
                    pcnt > 0 ? ": " : "", pcnt > 0 ? pollers : "");
        }
        advice_cnt++;
    }

    /* 建议 11: 幽灵/未归因底层物理 I/O */
    if (st.ghost_ops > 0 && (st.ghost_ops * 100ULL >= (total_phys_ops > 0 ? total_phys_ops * 25ULL : 1))) {
        if (g_is_cn) {
            fprintf(out, "  %s[MED ]%s 存在显著未归因底层 I/O (%llu 次, %s)，无对应文件层写入。\n"
                         "         建议: 排查 smartd 轮询(加 -n standby)、udisks2、node_exporter SMART 采集、MD/Btrfs/ZFS Scrub 或直写裸设备。\n",
                    BYEL, RST, (unsigned long long)st.ghost_ops, g_str);
        } else {
            fprintf(out, "  %s[MED ]%s Significant unattributed low-level I/O (%llu ops, %s) with no file events.\n"
                         "         Action: Check smartd (add '-n standby'), udisks2, SMART exporters, RAID/ZFS/Btrfs scrub, or raw device access.\n",
                    BYEL, RST, (unsigned long long)st.ghost_ops, g_str);
        }
        advice_cnt++;
    }

    if (advice_cnt == 0) {
        fprintf(out, "  %s[OK]%s  %s\n", BGRN, RST,
                g_is_cn ? "未检测到明显配置缺陷或异常唤醒源，当前磁盘 I/O 行为健康。"
                        : "No misconfigurations or abnormal wakeup blockers detected. Disk I/O looks healthy.");
    }

    /* 底部日志路径汇总 */
    fprintf(out, "\n%s%s%s\n", DIM, HR_LIGHT, RST);
    if (g_detail_path[0]) {
        fprintf(out, "  %-16s %s\n", g_is_cn ? "详细事件日志:" : "Detail Log:", g_detail_path);
    }
    if (g_summary_path[0]) {
        fprintf(out, "  %-16s %s\n", g_is_cn ? "问题总结报告:" : "Summary File:", g_summary_path);
    }
    fprintf(out, "%s%s%s\n", BCYN, HR_HEAVY, RST);
    fflush(out);
}

/* 原子写入 .summary.txt (先写 .tmp 再 rename，防止半截文件) */
static void write_summary_file_atomic(const char *reason, int is_final) {
    if (!g_summary_path[0]) return;
    char tmp_path[PATH_MAX + 8];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", g_summary_path);

    FILE *fp = fopen(tmp_path, "w");
    if (!fp) return;
    render_full_report(fp, 0, !g_ascii_only, reason, is_final);
    fclose(fp);
    rename(tmp_path, g_summary_path);
}

/* ==================== 实时阶段迷你总结 (解决“实时输出也要有问题总结”) ==================== */
static void emit_live_summary(int forced_by_usr1) {
    time_t now = time(NULL);

    static offender_t snap_off[MAX_OFFENDERS];
    static path_stat_t snap_paths[MAX_PATHS];
    global_stats_t st;
    int off_cnt = 0, path_cnt = 0;

    pthread_mutex_lock(&g_data_mtx);
    st = g_stats;
    time_t win_dur = (now > g_stats.win_start_ts) ? (now - g_stats.win_start_ts) : 1;
    off_cnt = g_offender_cnt;
    if (off_cnt > 0) memcpy(snap_off, g_offenders, (size_t)off_cnt * sizeof(offender_t));
    path_cnt = g_path_cnt;
    if (path_cnt > 0) memcpy(snap_paths, g_paths, (size_t)path_cnt * sizeof(path_stat_t));

    /* 重置当前阶段窗口计数 */
    g_stats.win_w_bytes = 0;
    g_stats.win_r_bytes = 0;
    g_stats.win_w_ops = 0;
    g_stats.win_r_ops = 0;
    g_stats.win_ioctl_bytes = 0;
    g_stats.win_ioctl_ops = 0;
    g_stats.win_probe_ops = 0;
    g_stats.win_sync_ops = 0;
    g_stats.win_wakeups = 0;
    g_stats.win_ghost_ops = 0;
    g_stats.win_start_ts = now;
    for (int i = 0; i < g_offender_cnt; i++) {
        g_offenders[i].win_write_bytes = 0;
        g_offenders[i].win_read_bytes = 0;
        g_offenders[i].win_ioctl_bytes = 0;
        g_offenders[i].win_ops = 0;
    }
    for (int i = 0; i < g_path_cnt; i++) {
        g_paths[i].win_bytes = 0;
    }
    pthread_mutex_unlock(&g_data_mtx);

    /* 同步刷新磁盘上的 .summary.txt (确保随时可查、掉电不丢汇总) */
    write_summary_file_atomic(forced_by_usr1
        ? (g_is_cn ? "SIGUSR1 实时快照" : "SIGUSR1 live snapshot")
        : (g_is_cn ? "运行中定时检查点" : "Periodic live checkpoint"), 0);

    /* 排名本阶段 Top 3 */
    static rank_item_t wrank[MAX_OFFENDERS];
    int wr_cnt = 0;
    for (int i = 0; i < off_cnt; i++) {
        if (!snap_off[i].valid || snap_off[i].win_ops == 0) continue;
        wrank[wr_cnt].idx = i;
        wrank[wr_cnt].bytes = snap_off[i].win_write_bytes + snap_off[i].win_read_bytes + snap_off[i].win_ioctl_bytes;
        wrank[wr_cnt].score = (double)snap_off[i].win_write_bytes * 1.2 +
                              (double)snap_off[i].win_read_bytes * 0.6 +
                              (double)snap_off[i].win_ioctl_bytes * 0.3 +
                              (double)snap_off[i].win_ops * 1024.0;
        wr_cnt++;
    }
    if (wr_cnt > 1) qsort(wrank, (size_t)wr_cnt, sizeof(rank_item_t), cmp_rank_desc);

    static rank_item_t wpath[MAX_PATHS];
    int wp_cnt = 0;
    for (int i = 0; i < path_cnt; i++) {
        if (!snap_paths[i].valid || snap_paths[i].win_bytes == 0) continue;
        wpath[wp_cnt].idx = i;
        wpath[wp_cnt].bytes = snap_paths[i].win_bytes;
        wpath[wp_cnt].score = (double)snap_paths[i].win_bytes;
        wp_cnt++;
    }
    if (wp_cnt > 1) qsort(wpath, (size_t)wp_cnt, sizeof(rank_item_t), cmp_rank_desc);

    char w_str[24], r_str[24], ioc_str[24], total_dur_s[24], win_dur_s[24];
    format_bytes(st.win_w_bytes, w_str, sizeof(w_str));
    format_bytes(st.win_r_bytes, r_str, sizeof(r_str));
    format_bytes(st.win_ioctl_bytes, ioc_str, sizeof(ioc_str));
    format_duration(now - g_start_ts, total_dur_s, sizeof(total_dur_s));
    format_duration(win_dur, win_dur_s, sizeof(win_dur_s));

    char top_line[384] = {0};
    if (wr_cnt == 0) {
        safe_copy(top_line, g_is_cn ? "本阶段无磁盘活动 (完全静默)" : "None (Disk Quiet)", sizeof(top_line));
    } else {
        size_t pos = 0;
        int lim = (wr_cnt < 3) ? wr_cnt : 3;
        for (int i = 0; i < lim; i++) {
            offender_t *o = &snap_off[wrank[i].idx];
            char ob[20];
            uint64_t btot = o->win_write_bytes + o->win_read_bytes + o->win_ioctl_bytes;
            format_bytes(btot, ob, sizeof(ob));
            int w = snprintf(top_line + pos, sizeof(top_line) - pos, "%s%d) %s[%s] %s(%llu)",
                             (i > 0) ? "  " : "", i + 1, o->comm, o->scope, ob,
                             (unsigned long long)o->win_ops);
            if (w < 0 || pos + (size_t)w >= sizeof(top_line)) break;
            pos += (size_t)w;
        }
    }

    char path_line[320] = {0};
    if (wp_cnt > 0) {
        char sp[80], pb[20];
        shorten_path(snap_paths[wpath[0].idx].path, sp, 56);
        format_bytes(snap_paths[wpath[0].idx].win_bytes, pb, sizeof(pb));
        snprintf(path_line, sizeof(path_line), "%s (%s)", sp, pb);
    }

    pthread_mutex_lock(&g_io_mtx);
    if ((!g_quiet && !g_daemon) || (forced_by_usr1 && !g_daemon)) {
        const char *tl = g_ascii_only ? "+--" : "┌──";
        const char *vl = g_ascii_only ? "|"   : "│";
        const char *bl = g_ascii_only ? "+--" : "└──";
        const char *hr = g_ascii_only
            ? "----------------------------------------------------------------------"
            : "──────────────────────────────────────────────────────────────────────";
        printf("\n%s%s %s (%s %s | %s %s) %s%s\n",
               c_bcyn(), tl,
               g_is_cn ? "实时阶段小结" : "LIVE SUMMARY",
               g_is_cn ? "近" : "Last", win_dur_s,
               g_is_cn ? "累计" : "Total", total_dur_s,
               hr, c_rst());
        printf("%s%s%s  %s: %s%s%s (%llu) | %s: %s%s%s (%llu) | %s: %s%llu%s | %s: %llu",
               c_bcyn(), vl, c_rst(),
               g_is_cn ? "写入" : "Write", c_bmag(), w_str, c_rst(), (unsigned long long)st.win_w_ops,
               g_is_cn ? "读取" : "Read",  c_bcyn(), r_str, c_rst(), (unsigned long long)st.win_r_ops,
               g_is_cn ? "唤醒" : "Wakeups",
               st.win_wakeups > 0 ? c_bred() : c_bgrn(), (unsigned long long)st.win_wakeups, c_rst(),
               g_is_cn ? "已过滤无害探测" : "SafeProbes(ignored)", (unsigned long long)st.win_probe_ops);
        if (st.win_ioctl_ops > 0) {
            printf(" | %sUnsafeIOCTL: %s (%llu)%s", c_yel(), ioc_str, (unsigned long long)st.win_ioctl_ops, c_rst());
        }
        if (st.win_ghost_ops > 0) {
            printf(" | Ghost: %llu", (unsigned long long)st.win_ghost_ops);
        }
        printf("\n");
        printf("%s%s%s  %s: %s\n",
               c_bcyn(), vl, c_rst(),
               g_is_cn ? "主要进程" : "Top Culprits", top_line);
        if (path_line[0]) {
            printf("%s%s%s  %s: %s\n",
                   c_bcyn(), vl, c_rst(),
                   g_is_cn ? "热点文件" : "Hot File", path_line);
        }
        int only_unsafe_ioctl = (st.win_w_ops == 0 && st.win_r_ops == 0 && st.win_ioctl_ops > 0);
        printf("%s%s%s  %s: %s%s%s",
               c_bcyn(), vl, c_rst(),
               g_is_cn ? "磁盘状态" : "Disk State",
               st.is_idle ? c_bgrn() : (only_unsafe_ioctl ? c_yel() : c_byel()),
               st.is_idle
                   ? (g_is_cn ? "IDLE (静默/可休眠)" : "IDLE (Quiet)")
                   : (only_unsafe_ioctl
                       ? (g_is_cn ? "DATA-IDLE (存在无保护 SMART 轮询)" : "DATA-IDLE (Unsafe SMART polling)")
                       : (g_is_cn ? "ACTIVE (活跃)" : "ACTIVE")),
               c_rst());
        if (g_summary_path[0]) {
            printf("  |  %s -> %s", g_is_cn ? "汇总已更新" : "Summary saved", g_summary_path);
        }
        printf("\n%s%s%s%s\n\n", c_bcyn(), bl, hr, c_rst());
        fflush(stdout);
    }

    if (g_detail_fp && !g_detail_is_csv) {
        fprintf(g_detail_fp,
                "--- [LIVE SUMMARY | Last %s | Total %s] Write:%s(%llu) Read:%s(%llu) IOCTL:%s(%llu) Probe:%llu Wakeups:%llu | Top: %s ---\n",
                win_dur_s, total_dur_s, w_str, (unsigned long long)st.win_w_ops,
                r_str, (unsigned long long)st.win_r_ops,
                ioc_str, (unsigned long long)st.win_ioctl_ops, (unsigned long long)st.win_probe_ops,
                (unsigned long long)st.win_wakeups, top_line);
        fflush(g_detail_fp);
    }
    pthread_mutex_unlock(&g_io_mtx);
}

/* ==================== 日志初始化、滚动与安全路径选择 ==================== */
static void derive_summary_path(const char *detail_path, char *out, size_t sz) {
    if (g_user_report_path && g_user_report_path[0]) {
        safe_copy(out, g_user_report_path, sz);
        return;
    }
    char base[PATH_MAX - 32];
    safe_copy(base, detail_path, sizeof(base));
    char *dot = strrchr(base, '.');
    char *slash = strrchr(base, '/');
    if (dot && (!slash || dot > slash)) *dot = '\0';
    snprintf(out, sz, "%s.summary.txt", base);
}

static void mkdir_parent_if_needed(const char *filepath) {
    char dir[PATH_MAX];
    safe_copy(dir, filepath, sizeof(dir));
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        mkdir(dir, 0755);
    }
}

static int open_detail_stream(const char *path) {
    mkdir_parent_if_needed(path);
    FILE *fp = fopen(path, "w");
    if (!fp) return -1;
    g_detail_fp = fp;
    safe_copy(g_detail_path, path, sizeof(g_detail_path));

    if (g_detail_is_csv) {
        fprintf(g_detail_fp,
                "Timestamp,Category,Disk,RW,Bytes,Ops,PID,Process,PPID,ParentProcess,"
                "ViaKthread,Confidence,Scope,Cmdline,Path,IsWakeup,IdleSec\n");
    } else {
        struct tm tm;
        time_t now = time(NULL);
        localtime_r(&now, &tm);
        char ts[32];
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
        fprintf(g_detail_fp,
                "# IOWATCH v%s Detailed Event Log\n"
                "# Started : %s\n"
                "# Mount   : %s (%s, %s)\n"
                "# Disks   : %s\n"
                "# Summary : %s\n"
                "# --------------------------------------------------------------------------------\n",
                VERSION, ts, g_mnt_point, g_fs_name, g_mnt_opts, g_disk_list_str, g_summary_path);
    }
    fflush(g_detail_fp);
    return 0;
}

static int setup_logging(void) {
    if (g_user_log_path && g_user_log_path[0]) {
        if (is_path_on_monitored_disk(g_user_log_path)) {
            fprintf(stderr, "Error: log file '%s' is on the monitored physical disk (would cause self-I/O)!\n",
                    g_user_log_path);
            return -1;
        }
        size_t len = strlen(g_user_log_path);
        g_detail_is_csv = (len >= 4 && strcasecmp(g_user_log_path + len - 4, ".csv") == 0) ? 1 : 0;
        safe_copy(g_detail_base, g_user_log_path, sizeof(g_detail_base));
        char *dot = strrchr(g_detail_base, '.');
        char *slash = strrchr(g_detail_base, '/');
        if (dot && (!slash || dot > slash)) *dot = '\0';

        derive_summary_path(g_user_log_path, g_summary_path, sizeof(g_summary_path));
        if (is_path_on_monitored_disk(g_summary_path)) {
            fprintf(stderr, "Error: summary report '%s' is on the monitored physical disk!\n", g_summary_path);
            return -1;
        }
        if (open_detail_stream(g_user_log_path) != 0) {
            fprintf(stderr, "Error: cannot open log file '%s': %s\n", g_user_log_path, strerror(errno));
            return -1;
        }
        g_last_roll_ts = time(NULL);
        return 0;
    }

    /* 未指定 -o 时：除非指定 --no-log，否则自动选择不在监控盘上的安全位置(/tmp 或内存盘 /dev/shm) */
    if (g_no_log) {
        if (g_user_report_path && g_user_report_path[0]) {
            if (is_path_on_monitored_disk(g_user_report_path)) {
                fprintf(stderr, "Error: summary report '%s' is on the monitored physical disk!\n", g_user_report_path);
                return -1;
            }
            safe_copy(g_summary_path, g_user_report_path, sizeof(g_summary_path));
        }
        return 0;
    }

    const char *safe_dir = NULL;
    if (access("/tmp", W_OK) == 0 && !is_path_on_monitored_disk("/tmp")) {
        safe_dir = "/tmp";
    } else if (access("/dev/shm", W_OK) == 0 && !is_path_on_monitored_disk("/dev/shm")) {
        safe_dir = "/dev/shm";
        safe_copy(g_log_notice,
                  g_is_cn ? "/tmp 在监控盘上，已自动切换至内存盘 /dev/shm 保存日志(零磁盘自IO)"
                          : "/tmp is on monitored disk; auto-logging safely to RAM tmpfs /dev/shm",
                  sizeof(g_log_notice));
    }

    if (!safe_dir) {
        safe_copy(g_log_notice,
                  g_is_cn ? "未找到监控盘外的安全日志目录，仅启用屏幕输出 (可用 -o 指定其他盘路径)"
                          : "No off-disk log dir available; screen-only mode (use -o on another disk)",
                  sizeof(g_log_notice));
        return 0;
    }

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    const char *d0 = (g_disk_cnt > 0) ? g_disks[0].name : "disk";
    char base[PATH_MAX - 32], dpath[PATH_MAX];
    snprintf(base, sizeof(base), "%s/iowatch_%s_%04d%02d%02d_%02d%02d%02d",
             safe_dir, d0, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
    safe_copy(g_detail_base, base, sizeof(g_detail_base));
    snprintf(dpath, sizeof(dpath), "%s.log", base);
    derive_summary_path(dpath, g_summary_path, sizeof(g_summary_path));
    g_detail_is_csv = 0;

    if (open_detail_stream(dpath) == 0) {
        g_last_roll_ts = now;
    }
    return 0;
}

static void check_rotate_log(void) {
    if (!g_detail_fp || g_roll_interval <= 0) return;
    time_t now = time(NULL);
    if (now - g_last_roll_ts < g_roll_interval) return;

    /* 滚动前先刷新一份最新摘要 */
    write_summary_file_atomic(g_is_cn ? "日志滚动检查点" : "Log rotation checkpoint", 0);

    struct tm tm;
    localtime_r(&now, &tm);
    char new_path[PATH_MAX + 64];
    snprintf(new_path, sizeof(new_path), "%.4000s_%04d%02d%02d_%02d%02d%02d.%s",
             g_detail_base[0] ? g_detail_base : "/tmp/iowatch",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec,
             g_detail_is_csv ? "csv" : "log");

    pthread_mutex_lock(&g_io_mtx);
    fflush(g_detail_fp);
    fclose(g_detail_fp);
    g_detail_fp = NULL;
    if (open_detail_stream(new_path) == 0) {
        g_last_roll_ts = now;
        if (!g_quiet && !g_daemon) {
            printf("%s[LOG]%s %s %s\n", c_cyn(), c_rst(),
                   g_is_cn ? "详细日志已滚动至:" : "Detailed log rotated to:", new_path);
            fflush(stdout);
        }
    }
    pthread_mutex_unlock(&g_io_mtx);
}

/* ==================== 启动横幅、帮助与参数解析 ==================== */
static void print_startup_banner(void) {
    if (g_daemon) return;
    const char *hr_heavy = g_ascii_only
        ? "============================================================================================"
        : "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━";
    const char *hr = g_ascii_only
        ? "--------------------------------------------------------------------------------------------"
        : "────────────────────────────────────────────────────────────────────────────────────────────";

    printf("%s%s%s\n", c_bcyn(), hr_heavy, c_rst());
    if (g_is_cn) {
        printf("  %sIOWATCH v%s%s  |  Linux 物理磁盘 I/O 与休眠唤醒根因分析工具\n",
               c_bold(), VERSION, c_rst());
    } else {
        printf("  %sIOWATCH v%s%s  |  Linux Physical Disk I/O & Wakeup Root-Cause Analyzer\n",
               c_bold(), VERSION, c_rst());
    }
    printf("%s%s%s\n", c_bcyn(), hr_heavy, c_rst());

    if (strcmp(g_mnt_real, g_mnt_point) != 0) {
        printf("  %-14s %s  (%s · %s)  [%s: %s]\n",
               g_is_cn ? "监控挂载点 :" : "Mount Point:", g_mnt_point, g_fs_name, g_mnt_opts,
               g_is_cn ? "输入路径" : "input", g_mnt_real);
    } else {
        printf("  %-14s %s  (%s · %s)\n",
               g_is_cn ? "监控挂载点 :" : "Mount Point:", g_mnt_point, g_fs_name, g_mnt_opts);
    }

    /* 打印底层磁盘与兄弟分区摘要 */
    printf("  %-14s ", g_is_cn ? "目标物理盘 :" : "Disks      :");
    for (int i = 0; i < g_disk_cnt; i++) {
        printf("%s%s%s [%s]%s",
               c_bold(), g_disks[i].name, c_rst(),
               g_disks[i].is_hdd ? "HDD" : "SSD/NVMe",
               (i + 1 < g_disk_cnt) ? ", " : "");
    }
    int sib_cnt = 0;
    for (int i = 0; i < g_dev_cnt; i++) {
        if (!g_devs[i].is_target_dev && !g_devs[i].is_whole_disk) {
            if (sib_cnt == 0) printf("  (%s: ", g_is_cn ? "同盘兄弟分区" : "siblings");
            else printf(", ");
            printf("%s%s%s%s%s",
                   g_devs[i].is_swap ? c_bred() : c_yel(),
                   g_devs[i].name,
                   g_devs[i].sibling_mount[0] ? "=" : "",
                   g_devs[i].sibling_mount[0] ? g_devs[i].sibling_mount : "",
                   c_rst());
            sib_cnt++;
        }
    }
    if (sib_cnt > 0) printf(")");
    printf("\n");

    printf("  %-14s BlockTrace(%s): %s%s%s  |  WritebackTrace: %s%s%s  |  Fanotify: %s%s%s",
           g_is_cn ? "采集引擎   :" : "Telemetry  :",
           g_trace_is_instance ? (g_is_cn ? "隔离实例" : "isolated") : "global",
           g_trace_enabled ? c_bgrn() : c_yel(), g_trace_enabled ? "ON" : "FALLBACK", c_rst(),
           g_wb_trace_enabled ? c_bgrn() : c_dim(), g_wb_trace_enabled ? "ON" : "OFF", c_rst(),
           c_bgrn(), g_monitor_read ? "R+W" : "WRITE", c_rst());
    if (g_zfs_txg_enabled) printf("  |  ZFS-TXG: %sON%s", c_bgrn(), c_rst());
    printf("\n");

    char dur_s[64];
    if (g_run_duration > 0) format_duration(g_run_duration, dur_s, sizeof(dur_s));
    else safe_copy(dur_s, g_is_cn ? "持续运行 (Ctrl+C 结束并生成总结)" : "Unlimited (Ctrl+C for full report)", sizeof(dur_s));

    printf("  %-14s Idle=%ds · Coalesce=%ds · LiveSummary=%ds · %s=%s\n",
           g_is_cn ? "运行参数   :" : "Settings   :",
           g_idle_threshold, g_coalesce_sec, g_summary_interval,
           g_is_cn ? "时长" : "Duration", dur_s);

    if (g_detail_path[0]) {
        printf("  %-14s %s%s%s\n", g_is_cn ? "详细日志   :" : "Detail Log :", c_cyn(), g_detail_path, c_rst());
    }
    if (g_summary_path[0]) {
        printf("  %-14s %s%s%s\n", g_is_cn ? "总结报告   :" : "Summary    :", c_cyn(), g_summary_path, c_rst());
    }
    if (g_log_notice[0]) {
        printf("  %s[i] %s%s\n", c_yel(), g_log_notice, c_rst());
    }
    if (g_swap_on_disk) {
        printf("  %s[!] %s (%s)%s\n", c_bred(),
               g_is_cn ? "静态告警: 检测到 Swap 位于被监控物理磁盘上!" : "Alert: Swap resides on monitored physical disk!",
               g_swap_devs, c_rst());
    }
    if (!g_has_noatime && g_any_hdd) {
        printf("  %s[!] %s (%s)%s\n", c_yel(),
               g_is_cn ? "静态提示: 机械盘挂载点未启用 noatime" : "Notice: HDD mount does not use noatime",
               g_mnt_opts, c_rst());
    }
    if (g_has_docker_dir && g_any_hdd) {
        printf("  %s[i] %s%s\n", c_dim(),
               g_is_cn ? "环境信息: 检测到该挂载点存在 Docker/Overlay 存储目录 (仅在发生真实写入时告警)"
                       : "Info: Docker/Overlay storage detected on this mount (alerts only on actual writes)",
               c_rst());
    }

    if (!g_quiet) {
        printf("\n%s%-12s %-7s %-6s %9s %4s  %-32s %-18s %s%s\n",
               c_bold(), "TIME", "TYPE", "DISK", "SIZE", "OPS",
               "PROCESS (CAUSALITY / PARENT)", "SCOPE", "TARGET / FILE", c_rst());
        printf("%s%s%s\n", c_dim(), hr, c_rst());
    } else {
        printf("\n  %s%s%s\n", c_dim(),
               g_is_cn ? "静默模式已开启: 实时事件仅写入日志，结束或 Ctrl+C 时自动打印完整问题总结。"
                       : "Quiet mode: live events suppressed on screen; full diagnostic report will print on exit.",
               c_rst());
    }
    fflush(stdout);
}

static void print_help(const char *prog) {
    if (g_is_cn) {
        printf(
            "IOWATCH v%s - Linux 物理磁盘 I/O 与休眠唤醒根因分析工具\n"
            "========================================================================\n"
            "用法: sudo %s [选项] <挂载点或目录>\n\n"
            "核心选项:\n"
            "  -L, --lang <cn|en>        界面语言 (默认自动跟随系统 LANG)\n"
            "  -o, --output <文件>       指定详细日志路径 (.csv 输出标准CSV, 否则输出易读日志)\n"
            "                            注意: 未指定时将自动在 /tmp 或 /dev/shm 保存详细日志与总结\n"
            "      --report <文件>       单独指定问题总结报告路径 (默认 <日志前缀>.summary.txt)\n"
            "      --no-log              禁用默认自动日志文件 (仅屏幕输出)\n"
            "  -e, --duration <时长>     运行时长: 如 30s, 10m, 1h, 2d\n"
            "  -s, --start <时间>        定时启动: +30s, +10m, +2h 或 YYYYMMDDHHMM\n"
            "  -r, --roll <间隔>         详细日志按周期滚动: 30m, 1h, 1d\n"
            "  -D, --daemon              后台守护运行 (kill <pid> 时仍会自动刷盘并输出完整总结)\n\n"
            "降噪与展示调优:\n"
            "  -i, --interval <秒>       实时同类事件合并窗口秒数 (默认 1; 0 表示逐条原始输出)\n"
            "      --raw                 等价于 -i 0 (禁用实时合并)\n"
            "  -S, --summary <秒>        实时阶段总结 & 磁盘报告检查点刷新间隔 (默认 60; 0 关闭屏显)\n"
            "  -I, --idle <秒>           静默/待机判定阈值秒数，用于捕获 WAKEUP 唤醒源 (默认 60)\n"
            "  -R, --read                额外追踪文件层读路径 (物理读默认已通过块层监控)\n"
            "  -m, --min-bytes <字节>    实时屏幕仅显示不小于该字节数的事件 (默认 0)\n"
            "  -p, --pid <PID>           仅实时展示指定 PID\n"
            "  -P, --process <名称>      仅实时展示进程名包含该关键字的事件\n"
            "  -x, --exclude <p1,p2>     实时屏蔽指定进程名 (逗号分隔)\n"
            "      --show-cache          实时显示纯页缓存命中 (默认隐藏以消除噪音)\n"
            "      --show-probes         显示休眠安全的无害探测 (默认自动过滤 hdparm -C / smartctl -n standby)\n"
            "  -q, --quiet               静默模式 (隐藏实时流，Ctrl+C/结束时仍打印完整总结)\n"
            "      --no-color            禁用 ANSI 彩色输出\n"
            "      --ascii               仅使用纯 ASCII 边框符号\n"
            "  -t, --test                仅探测磁盘拓扑、兄弟分区与静态环境诊断后退出\n"
            "  -d, --debug               打印详细调试日志到 stderr\n"
            "  -h, --help                显示本帮助\n\n"
            "提示:\n"
            "  * Ctrl+C (SIGINT) / kill (SIGTERM) / SIGHUP / 定时结束均保证输出完整日志与问题总结。\n"
            "  * 运行期间发送 kill -USR1 <pid> 可随时立即打印一次实时诊断总结而不中断监控。\n\n"
            "示例:\n"
            "  sudo %s /mnt/data                     # 交互式分析，Ctrl+C 自动生成详细日志与总结\n"
            "  sudo %s -e 30m -I 120 /mnt/hdd        # 监控30分钟，120秒静默后抓唤醒元凶\n"
            "  sudo %s -D -e 8h -o /tmp/hdd.csv /mnt # 后台彻夜监控8小时，输出标准CSV+总结报告\n",
            VERSION, prog, prog, prog, prog);
    } else {
        printf(
            "IOWATCH v%s - Linux Physical Disk I/O & Wakeup Root-Cause Analyzer\n"
            "========================================================================\n"
            "Usage: sudo %s [OPTIONS] <MOUNT_POINT_OR_DIR>\n\n"
            "Core Options:\n"
            "  -L, --lang <cn|en>        Output language (auto-detected from LANG by default)\n"
            "  -o, --output <file>       Detailed log path (.csv for RFC-4180 CSV, else readable .log)\n"
            "                            If omitted, auto-logs safely to /tmp (or /dev/shm)\n"
            "      --report <file>       Custom summary report path (default: <log_base>.summary.txt)\n"
            "      --no-log              Disable automatic off-disk log files\n"
            "  -e, --duration <dur>      Run duration: 30s, 10m, 1h, 2d\n"
            "  -s, --start <time>        Scheduled start: +30s, +10m, +2h, or YYYYMMDDHHMM\n"
            "  -r, --roll <interval>     Rotate detail log every: 30m, 1h, 1d\n"
            "  -D, --daemon              Daemon mode (graceful SIGTERM flushes full log & summary)\n\n"
            "Noise Reduction & Display:\n"
            "  -i, --interval <sec>      Live burst coalescing window in seconds (default: 1; 0=raw)\n"
            "      --raw                 Alias for -i 0 (print every correlated event)\n"
            "  -S, --summary <sec>       Live mini-summary & checkpoint interval (default: 60; 0=off)\n"
            "  -I, --idle <sec>          Quiet/standby threshold in seconds for WAKEUP tracking (default: 60)\n"
            "  -R, --read                Also capture file paths for reads (block reads always tracked)\n"
            "  -m, --min-bytes <N>       Hide live events smaller than N bytes (default: 0)\n"
            "  -p, --pid <PID>           Filter live display to PID\n"
            "  -P, --process <name>      Filter live display to process substring\n"
            "  -x, --exclude <p1,p2>     Exclude comma-separated process names from live display\n"
            "      --show-cache          Show RAM page-cache hits in live stream (off by default)\n"
            "      --show-probes         Show sleep-safe probes (hdparm -C / smartctl -n standby are filtered by default)\n"
            "  -q, --quiet               Suppress live stream (still prints final summary on exit)\n"
            "      --no-color            Disable ANSI colors\n"
            "      --ascii               Use ASCII borders instead of Unicode box drawing\n"
            "  -t, --test                Probe disk topology & static environment diagnosis only\n"
            "  -d, --debug               Verbose debug diagnostics to stderr\n"
            "  -h, --help                Show this help\n\n"
            "Signals:\n"
            "  * SIGINT (Ctrl+C), SIGTERM, SIGHUP, SIGQUIT, or duration expiry all guarantee full summary.\n"
            "  * Send SIGUSR1 (kill -USR1 <pid>) anytime for an instant live diagnostic snapshot.\n\n"
            "Examples:\n"
            "  sudo %s /mnt/data                     # Interactive trace; Ctrl+C prints full diagnosis\n"
            "  sudo %s -e 30m -I 120 /mnt/hdd        # 30-min spindown wakeup audit (120s idle window)\n"
            "  sudo %s -D -e 8h -o /tmp/hdd.csv /mnt # Overnight daemon run -> CSV + .summary.txt\n",
            VERSION, prog, prog, prog, prog);
    }
}

static time_t parse_duration_sec(const char *str) {
    if (!str || !str[0]) return 0;
    long val = 0;
    char unit = 0;
    int n = sscanf(str, "%ld%c", &val, &unit);
    if (n < 1 || val <= 0) return 0;
    if (n == 1) return (time_t)val;
    switch (tolower((unsigned char)unit)) {
        case 's': return (time_t)val;
        case 'm': return (time_t)(val * 60L);
        case 'h': return (time_t)(val * 3600L);
        case 'd': return (time_t)(val * 86400L);
        default:  return 0;
    }
}

static time_t parse_start_time(const char *str) {
    if (!str || !str[0]) return -1;
    if (str[0] == '+') {
        time_t off = parse_duration_sec(str + 1);
        return (off > 0) ? (time(NULL) + off) : -1;
    }
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    if (sscanf(str, "%4d%2d%2d%2d%2d", &y, &mo, &d, &h, &mi) != 5) return -1;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_isdst = -1;
    return mktime(&tm);
}

static void parse_excludes(const char *csv) {
    if (!csv) return;
    char copy[512];
    safe_copy(copy, csv, sizeof(copy));
    char *save = NULL;
    char *tok = strtok_r(copy, ",", &save);
    while (tok && g_exclude_cnt < MAX_EXCLUDES) {
        while (*tok == ' ') tok++;
        if (*tok) safe_copy(g_excludes[g_exclude_cnt++], tok, COMM_LEN);
        tok = strtok_r(NULL, ",", &save);
    }
}

/* ==================== 信号处理 (Async-Signal-Safe 双管道) ==================== */
static void init_nonblock_pipe(int fds[2]) {
    if (pipe(fds) == 0) {
        for (int i = 0; i < 2; i++) {
            int fl = fcntl(fds[i], F_GETFL, 0);
            if (fl >= 0) fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
            fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        }
    }
}

static void signal_handler(int sig) {
    int saved = errno;
    char b = 1;
    if (sig == SIGUSR1) {
        g_dump_flag = 1;
        if (g_main_pipe[1] >= 0) {
            ssize_t w = write(g_main_pipe[1], &b, 1);
            (void)w;
        }
    } else {
        if (!g_exit_flag) {
            g_exit_sig = sig;
            g_exit_flag = 1;
        }
        if (g_stop_pipe[1] >= 0) {
            ssize_t w = write(g_stop_pipe[1], &b, 1);
            (void)w;
        }
        if (g_main_pipe[1] >= 0) {
            ssize_t w = write(g_main_pipe[1], &b, 1);
            (void)w;
        }
    }
    errno = saved;
}

static void install_signals(void) {
    init_nonblock_pipe(g_stop_pipe);
    init_nonblock_pipe(g_main_pipe);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* 禁用 SA_RESTART，确保阻塞系统调用立即返回 */

    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP,  &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}

static const char *exit_reason_string(int sig, int duration_done) {
    if (duration_done) return g_is_cn ? "预设监控时长已到 (正常结束)" : "Scheduled duration completed (Normal exit)";
    switch (sig) {
        case SIGINT:  return g_is_cn ? "用户中断 (Ctrl+C / SIGINT)" : "User interrupt (Ctrl+C / SIGINT)";
        case SIGTERM: return g_is_cn ? "收到终止信号 (SIGTERM)" : "Terminated gracefully (SIGTERM)";
        case SIGHUP:  return g_is_cn ? "终端断开 (SIGHUP)" : "Terminal hangup (SIGHUP)";
        case SIGQUIT: return g_is_cn ? "收到退出信号 (SIGQUIT)" : "Quit signal (SIGQUIT)";
        default:      return g_is_cn ? "正常结束" : "Normal exit";
    }
}

/* ==================== 主入口 ==================== */
int main(int argc, char *argv[]) {
    g_self_pid = getpid();

    /* 自动根据系统 locale 决定默认语言，可通过 -L cn/en 显式覆盖 */
    const char *env_lang = getenv("LC_ALL");
    if (!env_lang || !env_lang[0]) env_lang = getenv("LANG");
    if (env_lang && strncasecmp(env_lang, "zh", 2) == 0) g_is_cn = 1;

    enum {
        OPT_REPORT = 1000,
        OPT_NO_LOG,
        OPT_NO_COLOR,
        OPT_ASCII,
        OPT_RAW,
        OPT_SHOW_CACHE,
        OPT_SHOW_PROBES,
        OPT_HIDE_PROBES
    };

    static struct option long_opts[] = {
        {"lang",       required_argument, 0, 'L'},
        {"output",     required_argument, 0, 'o'},
        {"report",     required_argument, 0, OPT_REPORT},
        {"no-log",     no_argument,       0, OPT_NO_LOG},
        {"no-color",   no_argument,       0, OPT_NO_COLOR},
        {"ascii",      no_argument,       0, OPT_ASCII},
        {"raw",        no_argument,       0, OPT_RAW},
        {"show-cache",  no_argument,       0, OPT_SHOW_CACHE},
        {"show-probes", no_argument,       0, OPT_SHOW_PROBES},
        {"hide-probes", no_argument,       0, OPT_HIDE_PROBES},
        {"read",       no_argument,       0, 'R'},
        {"pid",        required_argument, 0, 'p'},
        {"process",    required_argument, 0, 'P'},
        {"exclude",    required_argument, 0, 'x'},
        {"interval",   required_argument, 0, 'i'},
        {"summary",    required_argument, 0, 'S'},
        {"idle",       required_argument, 0, 'I'},
        {"min-bytes",  required_argument, 0, 'm'},
        {"daemon",     no_argument,       0, 'D'},
        {"start",      required_argument, 0, 's'},
        {"duration",   required_argument, 0, 'e'},
        {"roll",       required_argument, 0, 'r'},
        {"quiet",      no_argument,       0, 'q'},
        {"test",       no_argument,       0, 't'},
        {"debug",      no_argument,       0, 'd'},
        {"help",       no_argument,       0, 'h'},
        {0, 0, 0, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "L:o:Rp:P:x:i:S:I:m:Ds:e:r:qtdvh", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'L':
                g_is_cn = (strcasecmp(optarg, "cn") == 0 || strcasecmp(optarg, "zh") == 0) ? 1 : 0;
                break;
            case 'o': g_user_log_path = optarg; break;
            case OPT_REPORT: g_user_report_path = optarg; break;
            case OPT_NO_LOG: g_no_log = 1; break;
            case OPT_NO_COLOR: g_no_color = 1; break;
            case OPT_ASCII: g_ascii_only = 1; break;
            case OPT_RAW: g_coalesce_sec = 0; break;
            case OPT_SHOW_CACHE: g_show_cache = 1; break;
            case OPT_SHOW_PROBES: g_show_probes = 1; break;
            case OPT_HIDE_PROBES: g_show_probes = 0; break;
            case 'R': g_monitor_read = 1; break;
            case 'p': g_filter_pid = atoi(optarg); break;
            case 'P': g_filter_proc = optarg; break;
            case 'x': parse_excludes(optarg); break;
            case 'i': g_coalesce_sec = atoi(optarg); if (g_coalesce_sec < 0) g_coalesce_sec = 0; break;
            case 'S': g_summary_interval = atoi(optarg); if (g_summary_interval < 0) g_summary_interval = 0; break;
            case 'I': g_idle_threshold = atoi(optarg); if (g_idle_threshold < 5) g_idle_threshold = 5; break;
            case 'm': g_min_bytes = (uint64_t)strtoull(optarg, NULL, 10); break;
            case 'D': g_daemon = 1; break;
            case 's': g_start_str = optarg; break;
            case 'e': g_duration_str = optarg; break;
            case 'r': g_roll_str = optarg; break;
            case 'q': g_quiet = 1; break;
            case 't': g_test_mode = 1; break;
            case 'd':
            case 'v': g_debug = 1; break;
            case 'h': print_help(argv[0]); return 0;
            default:  print_help(argv[0]); return 1;
        }
    }

    if (optind >= argc) {
        fprintf(stderr, "%s\n", g_is_cn ? "错误: 缺少监控挂载点参数 (使用 --help 查看用法)" : "Error: missing mount point (see --help)");
        return 1;
    }

    if (geteuid() != 0) {
        fprintf(stderr, "%s\n", g_is_cn ? "错误: 需要 root 权限运行 (请使用 sudo)" : "Error: root privileges required (run with sudo)");
        return 1;
    }
    struct utsname uts;
    if (uname(&uts) != 0 || strcmp(uts.sysname, "Linux") != 0) {
        fprintf(stderr, "Error: Linux only\n");
        return 1;
    }

    /* 颜色自动感知：仅当 stdout 是 TTY 且未禁用颜色时开启 */
    const char *no_col_env = getenv("NO_COLOR");
    g_use_color = (!g_no_color && !g_daemon && isatty(STDOUT_FILENO) && (!no_col_env || !no_col_env[0])) ? 1 : 0;

    if (g_start_str) {
        g_scheduled_start = parse_start_time(g_start_str);
        if (g_scheduled_start == -1 || g_scheduled_start <= time(NULL)) {
            fprintf(stderr, "Error: invalid start time '%s'\n", g_start_str);
            return 1;
        }
    }
    if (g_duration_str) {
        g_run_duration = parse_duration_sec(g_duration_str);
        if (g_run_duration <= 0) {
            fprintf(stderr, "Error: invalid duration '%s' (examples: 30s, 10m, 1h)\n", g_duration_str);
            return 1;
        }
    }
    if (g_roll_str) {
        g_roll_interval = parse_duration_sec(g_roll_str);
        if (g_roll_interval <= 0) {
            fprintf(stderr, "Error: invalid roll interval '%s'\n", g_roll_str);
            return 1;
        }
    }

    if (discover_environment(argv[optind]) != 0) return 1;
    if (g_disk_cnt == 0 && !g_test_mode) {
        fprintf(stderr, "%s '%s'\n",
                g_is_cn ? "错误: 未能识别出底层物理磁盘:" : "Error: no underlying physical disk found for:",
                g_mnt_point);
        return 1;
    }

    if (g_test_mode) {
        print_startup_banner();
        printf("\n%s%s%s\n", c_bgrn(),
               g_is_cn ? "环境与磁盘拓扑探测完成 (-t 测试模式，未启动实时采集)。"
                       : "Topology & environment probe succeeded (-t test mode).",
               c_rst());
        return 0;
    }

    /* 初始化日志 (必须先通过自 I/O 检验) */
    if (setup_logging() != 0) return 1;
    if (g_daemon && !g_detail_fp && !g_summary_path[0]) {
        fprintf(stderr, "Error: daemon mode (-D) requires a writable off-disk log (-o <file>)\n");
        return 1;
    }

    /* 初始化 Fanotify */
    g_fan_fd = fanotify_init(FAN_CLASS_NOTIF | FAN_NONBLOCK | FAN_CLOEXEC, O_RDONLY | O_LARGEFILE);
    if (g_fan_fd < 0) {
        perror("fanotify_init");
        if (g_detail_fp) { fclose(g_detail_fp); g_detail_fp = NULL; }
        return 1;
    }
    uint64_t fan_mask = FAN_MODIFY | FAN_CLOSE_WRITE | FAN_EVENT_ON_CHILD;
    if (g_monitor_read || g_show_cache) fan_mask |= (FAN_OPEN | FAN_ACCESS);

    if (fanotify_mark(g_fan_fd, FAN_MARK_ADD | FAN_MARK_FILESYSTEM, fan_mask, AT_FDCWD, g_mnt_point) < 0) {
        /* 兼容 Linux < 4.20 (无 FAN_MARK_FILESYSTEM) */
        if (fanotify_mark(g_fan_fd, FAN_MARK_ADD | FAN_MARK_MOUNT, fan_mask, AT_FDCWD, g_mnt_point) < 0) {
            perror("fanotify_mark");
            close(g_fan_fd);
            if (g_detail_fp) { fclose(g_detail_fp); g_detail_fp = NULL; }
            return 1;
        }
        debug_log("Fallback to FAN_MARK_MOUNT\n");
    }

    /* 后台守护模式需先 daemonize，再安装信号和创建子线程 (fork 后子线程不继承!) */
    if (g_daemon) {
        if (daemon(0, 0) < 0) {
            perror("daemon");
            close(g_fan_fd);
            if (g_detail_fp) { fclose(g_detail_fp); g_detail_fp = NULL; }
            return 1;
        }
        g_self_pid = getpid();
        g_use_color = 0;
    }

    /* 初始化信号与双唤醒管道 */
    install_signals();

    /* 初始化隔离 Ftrace 实例 (自动全 CPU 捕获 + 内核态设备过滤) */
    setup_ftrace();

    /* 定时等待启动 (可被 Ctrl+C 立即安全打断并输出摘要) */
    if (g_scheduled_start > time(NULL)) {
        if (!g_daemon) {
            char ts[32];
            struct tm tm;
            localtime_r(&g_scheduled_start, &tm);
            strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
            printf("%s%s %s ...%s\n", c_yel(),
                   g_is_cn ? "等待到达预定启动时间:" : "Waiting for scheduled start:", ts, c_rst());
            fflush(stdout);
        }
        while (!g_exit_flag && time(NULL) < g_scheduled_start) {
            struct pollfd pfd = { .fd = g_main_pipe[0], .events = POLLIN };
            poll(&pfd, 1, 500);
        }
        if (g_exit_flag) {
            g_start_ts = time(NULL);
            const char *r = exit_reason_string((int)g_exit_sig, 0);
            if (!g_daemon) render_full_report(stdout, g_use_color, !g_ascii_only, r, 1);
            write_summary_file_atomic(r, 1);
            cleanup_ftrace();
            close(g_fan_fd);
            if (g_stop_pipe[0] >= 0) close(g_stop_pipe[0]);
            if (g_stop_pipe[1] >= 0) close(g_stop_pipe[1]);
            if (g_main_pipe[0] >= 0) close(g_main_pipe[0]);
            if (g_main_pipe[1] >= 0) close(g_main_pipe[1]);
            if (g_detail_fp) {
                if (!g_detail_is_csv) render_full_report(g_detail_fp, 0, !g_ascii_only, r, 1);
                fclose(g_detail_fp);
            }
            return 0;
        }
    }

    /* 记录基准时间与 diskstats 初值 */
    g_start_ts = time(NULL);
    g_last_summary_ts = g_start_ts;
    memset(&g_stats, 0, sizeof(g_stats));
    g_stats.last_io_ts = g_start_ts;
    g_stats.win_start_ts = g_start_ts;
    read_diskstats_deltas(NULL, NULL, NULL, 0);
    if (g_zfs_txg_enabled) poll_zfs_txg_commits();

    print_startup_banner();

    /* 启动三大协作线程 */
    if (pthread_create(&g_fan_th, NULL, fan_producer_thread, NULL) == 0) g_fan_th_started = 1;
    if (g_trace_enabled && pthread_create(&g_trace_th, NULL, trace_reader_thread, NULL) == 0) g_trace_th_started = 1;
    if (pthread_create(&g_analyzer_th, NULL, analyzer_thread, NULL) == 0) g_analyzer_th_started = 1;

    /* 主循环：事件驱动等待退出信号、SIGUSR1 快照、定时结束、日志滚动与阶段小结 */
    int duration_done = 0;
    while (!g_exit_flag) {
        struct pollfd pfd = { .fd = g_main_pipe[0], .events = POLLIN };
        int ret = poll(&pfd, 1, 500);
        if (ret > 0 && (pfd.revents & POLLIN)) {
            char drain[64];
            while (read(g_main_pipe[0], drain, sizeof(drain)) > 0) {}
        }

        if (g_dump_flag) {
            g_dump_flag = 0;
            emit_live_summary(1);
        }

        if (g_exit_flag) break;

        time_t now = time(NULL);
        if (g_run_duration > 0 && (now - g_start_ts) >= g_run_duration) {
            duration_done = 1;
            g_exit_flag = 1;
            if (g_stop_pipe[1] >= 0) {
                char b = 1;
                ssize_t w = write(g_stop_pipe[1], &b, 1);
                (void)w;
            }
            break;
        }

        if (g_roll_interval > 0 && (now - g_last_roll_ts) >= g_roll_interval) {
            check_rotate_log();
        }

        if (g_summary_interval > 0 && (now - g_last_summary_ts) >= g_summary_interval) {
            g_last_summary_ts = now;
            emit_live_summary(0);
        }
    }

    /* ==================== 优雅停机、全量排空与最终总结 (除 kill -9 外 100% 执行) ==================== */
    if (!g_daemon) {
        fprintf(stderr, "\n%s%s%s\n", c_dim(),
                g_is_cn ? "正在安全停止采集并生成最终诊断总结..." : "Stopping capture cleanly and generating final diagnosis...",
                c_rst());
    }

    /* 唤醒所有线程 */
    if (g_stop_pipe[1] >= 0) {
        char b = 1;
        ssize_t w = write(g_stop_pipe[1], &b, 1);
        (void)w;
    }
    pthread_mutex_lock(&g_ring_mtx);
    pthread_cond_broadcast(&g_ring_cnd);
    pthread_mutex_unlock(&g_ring_mtx);

    /* 先停生产者，再停统一分析器(保证最后一批缓冲全部落盘并计入总结) */
    if (g_fan_th_started)      pthread_join(g_fan_th, NULL);
    if (g_trace_th_started)    pthread_join(g_trace_th, NULL);
    if (g_analyzer_th_started) pthread_join(g_analyzer_th, NULL);

    /* 释放内核追踪实例与描述符 */
    cleanup_ftrace();
    if (g_fan_fd >= 0) { close(g_fan_fd); g_fan_fd = -1; }
    if (g_stop_pipe[0] >= 0) { close(g_stop_pipe[0]); g_stop_pipe[0] = -1; }
    if (g_stop_pipe[1] >= 0) { close(g_stop_pipe[1]); g_stop_pipe[1] = -1; }
    if (g_main_pipe[0] >= 0) { close(g_main_pipe[0]); g_main_pipe[0] = -1; }
    if (g_main_pipe[1] >= 0) { close(g_main_pipe[1]); g_main_pipe[1] = -1; }

    /* 采一次最终 diskstats 真值 */
    read_diskstats_deltas(NULL, NULL, NULL, 0);

    const char *reason = exit_reason_string((int)g_exit_sig, duration_done);

    /* 1. 屏幕输出最终完整诊断总结 (即使 -q 静默模式也输出最终总结，除非 -D 后台守护模式) */
    if (!g_daemon) {
        render_full_report(stdout, g_use_color, !g_ascii_only, reason, 1);
    }

    /* 2. 原子写入独立总结报告文件 (.summary.txt) */
    write_summary_file_atomic(reason, 1);

    /* 3. 若详细日志是纯文本 .log (非 .csv)，同步在末尾追加完整总结，确保单文件即全貌 */
    if (g_detail_fp) {
        if (!g_detail_is_csv) {
            render_full_report(g_detail_fp, 0, !g_ascii_only, reason, 1);
        }
        fflush(g_detail_fp);
        fclose(g_detail_fp);
        g_detail_fp = NULL;
    }

    return 0;
}
