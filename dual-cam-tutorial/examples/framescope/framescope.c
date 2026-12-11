/*
 * framescope.c (v1.3) - Reusable Embedded Linux Kernel Observability & Pruning Audit Tool
 *
 * Subcommands:
 *   1. framescope [monitor] [-i ms] [-d sec] [-o csv] [-j json]
 *                 [--assert-max-cpu N] [--assert-min-isp N] [--assert-max-xrun N] [--assert-max-dmabuf N]
 *                 [-- cmd args...]
 *      Samples CPU/IRQ/ctxt, media IRQs (rkcif/rkisp/rkvpss/rga/rkvenc/avsp/rkfec/i2c),
 *      rkisp-vir0/1 clk & IRQ/s, DMC DDR freq / trans_stat OPP residency / system_status,
 *      ALSA PCM capture state & xrun count, CMA/DMA-BUF + leak slope with <0.6% CPU overhead;
 *      outputs table, CSV, P50/P95 JSON, and optional CI pass/fail gate (exit code 2 on fail).
 *
 *   2. framescope boot-snap [-j boot.json]
 *      Captures complete Kernel Pruning & Boot Baseline snapshot (static sections, boot ms,
 *      Slab/Mem, modules, kthreads, active IRQs, DSI/AVSP/FEC hardware probe readiness).
 *
 *   3. framescope diff <before.json> <after.json>
 *      Compares any two FrameScope JSON snapshots (monitor or boot-snap) and prints
 *      a structured Before | After | Delta | Change% regression audit table.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FRAMESCOPE_VER "1.3"
#define MAX_SAMPLES 4096

struct cpu_stat {
    uint64_t user, nice, sys, idle, iowait, irq, softirq, steal;
    uint64_t ctxt;
};

struct irq_stat {
    uint64_t rkcif;
    uint64_t rkisp;
    uint64_t rkvpss;
    uint64_t rga_venc;
    uint64_t i2c_cam;
};

struct isp_vir_stat {
    int clk_mhz;
    uint64_t irq_cnt;
    uint64_t err_cnt;
    int frame_loss;
};

struct sample {
    double t_sec;
    double cpu_tot, cpu_sys, cpu_irq, cpu_sirq, cpu_iow;
    double ctxt_s;
    double irq_cif_s, irq_isp_s, irq_vpss_s, irq_rgavenc_s, irq_i2c_s;
    int isp0_clk, isp1_clk;
    double isp0_fps, isp1_fps;
    int isp0_loss, isp1_loss;
    int dmc_mhz, dmc_trans;
    int cpu_mhz;
    double temp_c;
    double mem_avail_mb, cma_used_mb, dmabuf_mb, dmabuf_peak_mb;
};

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) { (void)sig; g_stop = 1; }

static double mono_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int read_first_long(const char *path, long *out)
{
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    long v = 0;
    int ok = (fscanf(fp, "%ld", &v) == 1) ? 0 : -1;
    fclose(fp);
    if (ok == 0) *out = v;
    return ok;
}

static int read_cpu_stat(struct cpu_stat *cs)
{
    memset(cs, 0, sizeof(*cs));
    FILE *fp = fopen("/proc/stat", "r");
    if (!fp) return -1;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "cpu ", 4) == 0) {
            sscanf(line + 4, "%lu %lu %lu %lu %lu %lu %lu %lu",
                   &cs->user, &cs->nice, &cs->sys, &cs->idle,
                   &cs->iowait, &cs->irq, &cs->softirq, &cs->steal);
        } else if (strncmp(line, "ctxt ", 5) == 0) {
            sscanf(line + 5, "%lu", &cs->ctxt);
        }
    }
    fclose(fp);
    return 0;
}

static uint64_t sum_irq_line(const char *line)
{
    const char *p = strchr(line, ':');
    if (!p) return 0;
    p++;
    uint64_t sum = 0;
    for (int cpu = 0; cpu < 8; cpu++) {
        while (*p == ' ' || *p == '\t') p++;
        if (!isdigit((unsigned char)*p)) break;
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 10);
        if (end == p) break;
        sum += v;
        p = end;
    }
    return sum;
}

static int read_irq_stat(struct irq_stat *is)
{
    memset(is, 0, sizeof(*is));
    FILE *fp = fopen("/proc/interrupts", "r");
    if (!fp) return -1;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "rkcifhw"))
            is->rkcif += sum_irq_line(line);
        else if (strstr(line, "rkisp_hw"))
            is->rkisp += sum_irq_line(line);
        else if (strstr(line, "rkvpss_hw"))
            is->rkvpss += sum_irq_line(line);
        else if (strstr(line, "rga") || strstr(line, "rkvenc") || strstr(line, "avsp") || strstr(line, "rkfec"))
            is->rga_venc += sum_irq_line(line);
        else if (strstr(line, "21120000.i2c") || strstr(line, "21130000.i2c"))
            is->i2c_cam += sum_irq_line(line);
    }
    fclose(fp);
    return 0;
}

static int read_isp_vir(const char *path, struct isp_vir_stat *st)
{
    memset(st, 0, sizeof(*st));
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        long hz = 0;
        if (sscanf(line, "clk_isp_core %ld", &hz) == 1) {
            st->clk_mhz = (int)(hz / 1000000L);
        } else if (strstr(line, "Interrupt") && strstr(line, "Cnt:")) {
            const char *c = strstr(line, "Cnt:");
            const char *e = strstr(line, "ErrCnt:");
            if (c) st->irq_cnt = strtoull(c + 4, NULL, 10);
            if (e) st->err_cnt = strtoull(e + 7, NULL, 10);
        } else if (strstr(line, "Frame loss:")) {
            const char *fl = strstr(line, "Frame loss:");
            if (fl) st->frame_loss = atoi(fl + 11);
        }
    }
    fclose(fp);
    return 0;
}

struct dmc_res_stat {
    int transitions;
    uint64_t ms_low;   /* <= 528 MHz */
    uint64_t ms_mid;   /* 780 MHz */
    uint64_t ms_high;  /* >= 1000 MHz (1332 MHz) */
};

static void read_dmc_residency(struct dmc_res_stat *r)
{
    memset(r, 0, sizeof(*r));
    FILE *fp = fopen("/sys/class/devfreq/dmc/trans_stat", "r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "Total transition")) {
            const char *p = strchr(line, ':');
            if (p) r->transitions = atoi(p + 1);
            break;
        }
        const char *colon = strchr(line, ':');
        if (!colon) continue;
        /* Parse frequency on left of ':' (skip optional leading '*') */
        const char *p = line;
        while (*p && (*p == ' ' || *p == '*')) p++;
        if (!isdigit((unsigned char)*p)) continue;
        long hz = strtol(p, NULL, 10);
        if (hz < 100000000L) continue;
        /* Last integer token on line is time(ms) */
        const char *q = colon + 1;
        uint64_t last_val = 0;
        while (*q) {
            while (*q && !isdigit((unsigned char)*q)) q++;
            if (!*q) break;
            char *endp = NULL;
            last_val = strtoull(q, &endp, 10);
            q = endp;
        }
        long mhz = hz / 1000000L;
        if (mhz >= 1000) r->ms_high += last_val;
        else if (mhz >= 700) r->ms_mid += last_val;
        else r->ms_low += last_val;
    }
    fclose(fp);
}

static int read_dmc_transitions(void)
{
    struct dmc_res_stat r;
    read_dmc_residency(&r);
    return r.transitions;
}

static void read_dmc_gov_and_status(char *gov, size_t gsz, char *sys_st, size_t ssz)
{
    snprintf(gov, gsz, "unknown");
    snprintf(sys_st, ssz, "0x0");
    FILE *fp = fopen("/sys/class/devfreq/dmc/governor", "r");
    if (fp) {
        if (fgets(gov, (int)gsz, fp)) {
            char *nl = strpbrk(gov, "\r\n");
            if (nl) *nl = '\0';
        }
        fclose(fp);
    }
    fp = fopen("/sys/class/devfreq/dmc/system_status", "r");
    if (fp) {
        if (fgets(sys_st, (int)ssz, fp)) {
            char *nl = strpbrk(sys_st, "\r\n");
            if (nl) *nl = '\0';
        }
        fclose(fp);
    }
}

static void read_alsa_pcm_capture(int *is_running, int *is_xrun, long *delay_frames)
{
    *is_running = 0;
    *is_xrun = 0;
    *delay_frames = 0;
    FILE *fp = fopen("/proc/asound/card0/pcm0c/sub0/status", "r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "state: RUNNING")) *is_running = 1;
        else if (strstr(line, "state: XRUN")) *is_xrun = 1;
        else if (strncmp(line, "delay", 5) == 0) {
            const char *c = strchr(line, ':');
            if (c) *delay_frames = strtol(c + 1, NULL, 10);
        }
    }
    fclose(fp);
}

static void read_mem_dmabuf(double *avail_mb, double *cma_used_mb,
                            double *dmabuf_mb, double *dmabuf_peak_mb)
{
    *avail_mb = *cma_used_mb = *dmabuf_mb = *dmabuf_peak_mb = 0.0;
    long cma_tot = 0, cma_free = 0, mem_avail = 0;
    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            long val = 0;
            if (sscanf(line, "MemAvailable: %ld kB", &val) == 1) mem_avail = val;
            else if (sscanf(line, "CmaTotal: %ld kB", &val) == 1) cma_tot = val;
            else if (sscanf(line, "CmaFree: %ld kB", &val) == 1) cma_free = val;
        }
        fclose(fp);
    }
    *avail_mb = mem_avail / 1024.0;
    *cma_used_mb = (cma_tot >= cma_free) ? (cma_tot - cma_free) / 1024.0 : 0.0;

    fp = fopen("/proc/rk_dmabuf/size", "r");
    if (fp) {
        long kib = 0;
        if (fscanf(fp, "Total: %ld", &kib) == 1) *dmabuf_mb = kib / 1024.0;
        fclose(fp);
    }
    fp = fopen("/proc/rk_dmabuf/peak", "r");
    if (fp) {
        long mib = 0;
        if (fscanf(fp, "Peak: %ld", &mib) == 1) *dmabuf_peak_mb = (double)mib;
        fclose(fp);
    }
}

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

static double percentile(double *arr, int n, double pct)
{
    if (n <= 0) return 0.0;
    double *tmp = malloc((size_t)n * sizeof(double));
    memcpy(tmp, arr, (size_t)n * sizeof(double));
    qsort(tmp, (size_t)n, sizeof(double), cmp_double);
    int idx = (int)((pct / 100.0) * (n - 1) + 0.5);
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    double v = tmp[idx];
    free(tmp);
    return v;
}

/* ==================== Subcommand: boot-snap (Kernel Pruning Audit) ==================== */
static int run_boot_snap(int argc, char **argv)
{
    const char *json_path = NULL;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-j") == 0 && i + 1 < argc) json_path = argv[++i];
    }

    long kcode = 0, rwdata = 0, rodata = 0, kinit = 0, kbss = 0, kreserved = 0, kcma = 0;
    double cam0_ms = -1, cam1_ms = -1, free_init_ms = -1;

    FILE *pp = popen("dmesg", "r");
    if (pp) {
        char line[1024];
        while (fgets(line, sizeof(line), pp)) {
            double ts = 0.0;
            int has_ts = (sscanf(line, "[%lf]", &ts) == 1);
            if (strstr(line, "Memory:") && strstr(line, "kernel code")) {
                const char *p;
                if ((p = strstr(line, "kernel code"))) {
                    /* backtrack to number before "K kernel code" */
                    sscanf(strstr(line, "(") + 1, "%ldK kernel code, %ldK rwdata, %ldK rodata, %ldK init, %ldK bss, %ldK reserved, %ldK cma-reserved",
                           &kcode, &rwdata, &rodata, &kinit, &kbss, &kreserved, &kcma);
                }
            } else if (has_ts && strstr(line, "imx415 3-001a: Detected")) {
                cam0_ms = ts * 1000.0;
            } else if (has_ts && strstr(line, "imx415 4-001a: Detected")) {
                cam1_ms = ts * 1000.0;
            } else if (has_ts && strstr(line, "Freeing unused kernel memory")) {
                free_init_ms = ts * 1000.0;
            }
        }
        pclose(pp);
    }

    long mem_tot = 0, mem_avail = 0, slab = 0, sunreclaim = 0, kstack = 0, ptables = 0, cma_tot = 0, cma_free = 0;
    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            long v = 0;
            if (sscanf(line, "MemTotal: %ld kB", &v) == 1) mem_tot = v;
            else if (sscanf(line, "MemAvailable: %ld kB", &v) == 1) mem_avail = v;
            else if (sscanf(line, "Slab: %ld kB", &v) == 1) slab = v;
            else if (sscanf(line, "SUnreclaim: %ld kB", &v) == 1) sunreclaim = v;
            else if (sscanf(line, "KernelStack: %ld kB", &v) == 1) kstack = v;
            else if (sscanf(line, "PageTables: %ld kB", &v) == 1) ptables = v;
            else if (sscanf(line, "CmaTotal: %ld kB", &v) == 1) cma_tot = v;
            else if (sscanf(line, "CmaFree: %ld kB", &v) == 1) cma_free = v;
        }
        fclose(fp);
    }

    int mod_cnt = 0;
    long mod_bytes = 0;
    fp = fopen("/proc/modules", "r");
    if (fp) {
        char line[256], mname[128];
        long msz = 0;
        while (fgets(line, sizeof(line), fp)) {
            if (sscanf(line, "%127s %ld", mname, &msz) == 2) {
                mod_cnt++;
                mod_bytes += msz;
            }
        }
        fclose(fp);
    }

    int irq_lines = 0;
    fp = fopen("/proc/interrupts", "r");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            if (strchr(line, ':') && isdigit((unsigned char)line[2])) irq_lines++;
        }
        fclose(fp);
    }

    int kthreads = 0, total_procs = 0;
    DIR *dp = opendir("/proc");
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp))) {
            if (!isdigit((unsigned char)de->d_name[0])) continue;
            total_procs++;
            char pbuf[300];
            snprintf(pbuf, sizeof(pbuf), "/proc/%s/cmdline", de->d_name);
            int fd = open(pbuf, O_RDONLY);
            if (fd >= 0) {
                char c;
                if (read(fd, &c, 1) == 0) kthreads++;
                close(fd);
            }
        }
        closedir(dp);
    }

    char dsi_stat[32] = "absent";
    fp = fopen("/proc/device-tree/dsi@22120000/status", "r");
    if (fp) {
        size_t n = fread(dsi_stat, 1, sizeof(dsi_stat) - 1, fp);
        dsi_stat[n] = '\0';
        fclose(fp);
    }

    double dmabuf_mb = 0, dmabuf_peak_mb = 0, dummy1 = 0, dummy2 = 0;
    read_mem_dmabuf(&dummy1, &dummy2, &dmabuf_mb, &dmabuf_peak_mb);

    long static_total_kb = kcode + rwdata + rodata + kbss;

    int avsp_ready = (access("/dev/rockchip_avsp", F_OK) == 0) ? 1 : 0;
    int fec_ready  = (access("/proc/rkfec_offline", F_OK) == 0) ? 1 : 0;
    int drm_cards  = (access("/dev/dri/card0", F_OK) == 0) ? 1 : 0;

    printf("=== FrameScope v%s Kernel Pruning & Boot Baseline Snapshot ===\n", FRAMESCOPE_VER);
    printf("  Static Kernel : total=%ld KiB (code=%ld rodata=%ld rwdata=%ld bss=%ld init=%ld)\n",
           static_total_kb, kcode, rodata, rwdata, kbss, kinit);
    printf("  Boot Timing   : cam0_probe=%.1f ms | cam1_probe=%.1f ms | kernel_init_done=%.1f ms\n",
           cam0_ms, cam1_ms, free_init_ms);
    printf("  Runtime Mem   : MemTotal=%ld KiB | MemAvailable=%ld KiB | Slab=%ld KiB (Unreclaim=%ld KiB)\n",
           mem_tot, mem_avail, slab, sunreclaim);
    printf("  Kernel Struct : KernelStack=%ld KiB | PageTables=%ld KiB | CMA=%ld/%ld KiB | DMABUF=%.1f MiB\n",
           kstack, ptables, cma_tot - cma_free, cma_tot, dmabuf_mb);
    printf("  Subsystems    : modules=%d (%ld KiB) | kthreads=%d/%d procs | active_irqs=%d | dsi=%s\n",
           mod_cnt, mod_bytes / 1024, kthreads, total_procs, irq_lines, dsi_stat);
    printf("  Media Probes  : avsp=%d | fec=%d | drm_card0=%d\n", avsp_ready, fec_ready, drm_cards);

    if (json_path) {
        FILE *jf = fopen(json_path, "w");
        if (jf) {
            fprintf(jf, "{\n"
                        "  \"kernel_static_kb\": %ld,\n"
                        "  \"kernel_code_kb\": %ld,\n"
                        "  \"kernel_rodata_kb\": %ld,\n"
                        "  \"kernel_rwdata_kb\": %ld,\n"
                        "  \"kernel_bss_kb\": %ld,\n"
                        "  \"kernel_init_kb\": %ld,\n"
                        "  \"boot_cam0_ms\": %.1f,\n"
                        "  \"boot_cam1_ms\": %.1f,\n"
                        "  \"boot_init_done_ms\": %.1f,\n"
                        "  \"mem_total_kb\": %ld,\n"
                        "  \"mem_avail_kb\": %ld,\n"
                        "  \"slab_kb\": %ld,\n"
                        "  \"slab_unreclaim_kb\": %ld,\n"
                        "  \"kernel_stack_kb\": %ld,\n"
                        "  \"pagetables_kb\": %ld,\n"
                        "  \"cma_total_kb\": %ld,\n"
                        "  \"dmabuf_mb\": %.2f,\n"
                        "  \"modules_cnt\": %d,\n"
                        "  \"modules_kb\": %ld,\n"
                        "  \"kthreads\": %d,\n"
                        "  \"active_irqs\": %d,\n"
                        "  \"avsp_ready\": %d,\n"
                        "  \"fec_ready\": %d,\n"
                        "  \"drm_card0\": %d\n"
                        "}\n",
                    static_total_kb, kcode, rodata, rwdata, kbss, kinit,
                    cam0_ms, cam1_ms, free_init_ms,
                    mem_tot, mem_avail, slab, sunreclaim, kstack, ptables, cma_tot,
                    dmabuf_mb, mod_cnt, mod_bytes / 1024, kthreads, irq_lines,
                    avsp_ready, fec_ready, drm_cards);
            fclose(jf);
        }
    }
    return 0;
}

/* ==================== Subcommand: diff (A/B/A JSON Regression Comparator) ==================== */
struct kv_item {
    char key[64];
    double val;
};

static int load_flat_json(const char *path, struct kv_item *items, int max_n)
{
    FILE *fp = fopen(path, "r");
    if (!fp) {
        fprintf(stderr, "framescope diff: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    char line[512];
    int n = 0;
    while (fgets(line, sizeof(line), fp) && n < max_n) {
        const char *q1 = strchr(line, '"');
        if (!q1) continue;
        const char *q2 = strchr(q1 + 1, '"');
        if (!q2) continue;
        const char *col = strchr(q2 + 1, ':');
        if (!col) continue;
        size_t klen = (size_t)(q2 - q1 - 1);
        if (klen == 0 || klen >= sizeof(items[n].key)) continue;
        char *end = NULL;
        double v = strtod(col + 1, &end);
        if (end == col + 1) continue;
        memcpy(items[n].key, q1 + 1, klen);
        items[n].key[klen] = '\0';
        items[n].val = v;
        n++;
    }
    fclose(fp);
    return n;
}

static int run_diff(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "Usage: framescope diff <before.json> <after.json>\n");
        return 1;
    }
    struct kv_item a[64], b[64];
    int na = load_flat_json(argv[0], a, 64);
    int nb = load_flat_json(argv[1], b, 64);
    if (na < 0 || nb < 0) return 1;

    printf("=== FrameScope v%s A/B Regression Diff ===\n", FRAMESCOPE_VER);
    printf("  BEFORE: %s\n  AFTER : %s\n", argv[0], argv[1]);
    printf("%-22s | %11s | %11s | %11s | %9s\n", "Metric", "Before", "After", "Delta", "Change%");
    printf("-----------------------+-------------+-------------+-------------+----------\n");
    for (int i = 0; i < na; i++) {
        for (int j = 0; j < nb; j++) {
            if (strcmp(a[i].key, b[j].key) == 0) {
                double d = b[j].val - a[i].val;
                double pct = fabs(a[i].val) > 1e-6 ? (100.0 * d / a[i].val) : 0.0;
                printf("%-22s | %11.2f | %11.2f | %+11.2f | %+8.1f%%\n",
                       a[i].key, a[i].val, b[j].val, d, pct);
                break;
            }
        }
    }
    return 0;
}

/* ==================== Subcommand: monitor (Live Multi-Subsystem Sampler) ==================== */
static int run_monitor(int argc, char **argv)
{
    int interval_ms = 250;
    double duration_s = 5.0;
    const char *csv_path = NULL;
    const char *json_path = NULL;
    double assert_max_cpu = -1.0;
    double assert_min_isp = -1.0;
    int    assert_max_xrun = -1;
    double assert_max_dmabuf = -1.0;
    int cmd_idx = -1;

    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) {
            cmd_idx = i + 1;
            break;
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            interval_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            duration_s = atof(argv[++i]);
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            csv_path = argv[++i];
        } else if (strcmp(argv[i], "-j") == 0 && i + 1 < argc) {
            json_path = argv[++i];
        } else if (strcmp(argv[i], "--assert-max-cpu") == 0 && i + 1 < argc) {
            assert_max_cpu = atof(argv[++i]);
        } else if (strcmp(argv[i], "--assert-min-isp") == 0 && i + 1 < argc) {
            assert_min_isp = atof(argv[++i]);
        } else if (strcmp(argv[i], "--assert-max-xrun") == 0 && i + 1 < argc) {
            assert_max_xrun = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--assert-max-dmabuf") == 0 && i + 1 < argc) {
            assert_max_dmabuf = atof(argv[++i]);
        } else {
            fprintf(stderr, "Usage: framescope [monitor] [-i ms] [-d sec] [-o csv] [-j json] [--assert-* N] [-- cmd args...]\n"
                            "       framescope boot-snap [-j boot.json]\n"
                            "       framescope diff <before.json> <after.json>\n");
            return 1;
        }
    }
    if (interval_ms < 50) interval_ms = 50;

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    pid_t child = -1;
    if (cmd_idx > 0 && cmd_idx < argc) {
        child = fork();
        if (child == 0) {
            execvp(argv[cmd_idx], &argv[cmd_idx]);
            perror("execvp");
            _exit(127);
        }
    }

    FILE *csv = NULL;
    if (csv_path) {
        csv = fopen(csv_path, "w");
        if (csv) {
            fprintf(csv, "t_s,cpu_tot,cpu_sys,cpu_irq,cpu_sirq,ctxt_s,irq_cif_s,irq_isp_s,irq_vpss_s,irq_rgavenc_s,irq_i2c_s,"
                         "isp0_clk_mhz,isp1_clk_mhz,isp0_irq_s,isp1_irq_s,isp0_loss,isp1_loss,"
                         "dmc_mhz,dmc_trans,cpu_mhz,temp_c,mem_avail_mb,cma_used_mb,dmabuf_mb,dmabuf_peak_mb\n");
        }
    }

    struct rusage ru0, ru1;
    getrusage(RUSAGE_SELF, &ru0);

    struct cpu_stat prev_cpu, cur_cpu;
    struct irq_stat prev_irq, cur_irq;
    struct isp_vir_stat prev_isp0, cur_isp0, prev_isp1, cur_isp1;
    read_cpu_stat(&prev_cpu);
    read_irq_stat(&prev_irq);
    read_isp_vir("/proc/rkisp-vir0", &prev_isp0);
    read_isp_vir("/proc/rkisp-vir1", &prev_isp1);
    struct dmc_res_stat start_dmc_res, end_dmc_res;
    read_dmc_residency(&start_dmc_res);
    int start_dmc_trans = start_dmc_res.transitions;
    int prev_dmc_trans = start_dmc_trans;
    int alsa_active_samples = 0, alsa_xrun_hits = 0;
    long alsa_delay_max = 0;
    char dmc_gov[64], dmc_sys_st[32];
    read_dmc_gov_and_status(dmc_gov, sizeof(dmc_gov), dmc_sys_st, sizeof(dmc_sys_st));

    struct sample *samps = calloc(MAX_SAMPLES, sizeof(struct sample));
    int n_samp = 0;

    double t_start = mono_sec();
    double t_prev = t_start;

    printf(" t(s) |  CPU%% (sys/irq/siq) |  ctxt/s | CIF/s ISP/s VPSS/s VENC/s I2C/s | ISPclk | vir0/vir1 IRQ/s | DMC(MHz) |  Temp | CMA/DMABUF(MiB)\n");
    printf("------+---------------------+---------+---------------------------------+--------+-----------------+----------+-------+----------------\n");

    while (!g_stop && n_samp < MAX_SAMPLES) {
        usleep((useconds_t)interval_ms * 1000U);
        double t_now = mono_sec();
        double dt = t_now - t_prev;
        if (dt <= 1e-6) continue;

        read_cpu_stat(&cur_cpu);
        read_irq_stat(&cur_irq);
        read_isp_vir("/proc/rkisp-vir0", &cur_isp0);
        read_isp_vir("/proc/rkisp-vir1", &cur_isp1);

        uint64_t du = (cur_cpu.user - prev_cpu.user) + (cur_cpu.nice - prev_cpu.nice);
        uint64_t ds = cur_cpu.sys - prev_cpu.sys;
        uint64_t di = cur_cpu.idle - prev_cpu.idle;
        uint64_t dw = cur_cpu.iowait - prev_cpu.iowait;
        uint64_t dq = cur_cpu.irq - prev_cpu.irq;
        uint64_t dq2 = cur_cpu.softirq - prev_cpu.softirq;
        uint64_t dtot = du + ds + di + dw + dq + dq2 + (cur_cpu.steal - prev_cpu.steal);
        if (dtot == 0) dtot = 1;

        struct sample *s = &samps[n_samp];
        s->t_sec = t_now - t_start;
        s->cpu_tot = 100.0 * (double)(dtot - di) / (double)dtot;
        s->cpu_sys = 100.0 * (double)ds / (double)dtot;
        s->cpu_irq = 100.0 * (double)dq / (double)dtot;
        s->cpu_sirq = 100.0 * (double)dq2 / (double)dtot;
        s->cpu_iow = 100.0 * (double)dw / (double)dtot;
        s->ctxt_s = (double)(cur_cpu.ctxt - prev_cpu.ctxt) / dt;

        s->irq_cif_s     = (double)(cur_irq.rkcif    - prev_irq.rkcif)    / dt;
        s->irq_isp_s     = (double)(cur_irq.rkisp    - prev_irq.rkisp)    / dt;
        s->irq_vpss_s    = (double)(cur_irq.rkvpss   - prev_irq.rkvpss)   / dt;
        s->irq_rgavenc_s = (double)(cur_irq.rga_venc - prev_irq.rga_venc) / dt;
        s->irq_i2c_s     = (double)(cur_irq.i2c_cam  - prev_irq.i2c_cam)  / dt;

        s->isp0_clk = cur_isp0.clk_mhz;
        s->isp1_clk = cur_isp1.clk_mhz;
        uint64_t d_isp0 = (cur_isp0.irq_cnt >= prev_isp0.irq_cnt) ? (cur_isp0.irq_cnt - prev_isp0.irq_cnt) : cur_isp0.irq_cnt;
        uint64_t d_isp1 = (cur_isp1.irq_cnt >= prev_isp1.irq_cnt) ? (cur_isp1.irq_cnt - prev_isp1.irq_cnt) : cur_isp1.irq_cnt;
        s->isp0_fps = (double)d_isp0 / dt;
        s->isp1_fps = (double)d_isp1 / dt;
        s->isp0_loss = cur_isp0.frame_loss;
        s->isp1_loss = cur_isp1.frame_loss;

        long dmc_hz = 0, cpu_khz = 0, temp_mc = 0;
        read_first_long("/sys/class/devfreq/dmc/cur_freq", &dmc_hz);
        read_first_long("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", &cpu_khz);
        read_first_long("/sys/class/thermal/thermal_zone0/temp", &temp_mc);
        int cur_dmc_trans = read_dmc_transitions();
        s->dmc_mhz = (int)(dmc_hz / 1000000L);
        s->dmc_trans = (cur_dmc_trans >= prev_dmc_trans) ? (cur_dmc_trans - prev_dmc_trans) : 0;
        s->cpu_mhz = (int)(cpu_khz / 1000L);
        s->temp_c = temp_mc / 1000.0;

        read_mem_dmabuf(&s->mem_avail_mb, &s->cma_used_mb, &s->dmabuf_mb, &s->dmabuf_peak_mb);

        int a_run = 0, a_xrun = 0;
        long a_delay = 0;
        read_alsa_pcm_capture(&a_run, &a_xrun, &a_delay);
        if (a_run) alsa_active_samples++;
        if (a_xrun) alsa_xrun_hits++;
        if (a_delay > alsa_delay_max) alsa_delay_max = a_delay;
        if (s->isp0_clk > 100)
            read_dmc_gov_and_status(dmc_gov, sizeof(dmc_gov), dmc_sys_st, sizeof(dmc_sys_st));

        printf("%5.2f | %5.1f (%4.1f/%3.1f/%3.1f) | %7.0f | %5.0f %5.0f %6.0f %6.0f %5.0f | %4dM | %6.1f / %6.1f | %4d (+%d) | %4.1fC | %4.1f / %5.1f\n",
               s->t_sec, s->cpu_tot, s->cpu_sys, s->cpu_irq, s->cpu_sirq,
               s->ctxt_s, s->irq_cif_s, s->irq_isp_s, s->irq_vpss_s, s->irq_rgavenc_s, s->irq_i2c_s,
               s->isp0_clk, s->isp0_fps, s->isp1_fps, s->dmc_mhz, s->dmc_trans,
               s->temp_c, s->cma_used_mb, s->dmabuf_mb);
        fflush(stdout);

        if (csv) {
            fprintf(csv, "%.3f,%.2f,%.2f,%.2f,%.2f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%d,%d,%.1f,%.1f,%d,%d,%d,%d,%d,%.2f,%.2f,%.2f,%.2f,%.2f\n",
                    s->t_sec, s->cpu_tot, s->cpu_sys, s->cpu_irq, s->cpu_sirq, s->ctxt_s,
                    s->irq_cif_s, s->irq_isp_s, s->irq_vpss_s, s->irq_rgavenc_s, s->irq_i2c_s,
                    s->isp0_clk, s->isp1_clk, s->isp0_fps, s->isp1_fps, s->isp0_loss, s->isp1_loss,
                    s->dmc_mhz, s->dmc_trans, s->cpu_mhz, s->temp_c,
                    s->mem_avail_mb, s->cma_used_mb, s->dmabuf_mb, s->dmabuf_peak_mb);
        }

        prev_cpu = cur_cpu;
        prev_irq = cur_irq;
        prev_isp0 = cur_isp0;
        prev_isp1 = cur_isp1;
        prev_dmc_trans = cur_dmc_trans;
        t_prev = t_now;
        n_samp++;

        if (child > 0) {
            int status = 0;
            if (waitpid(child, &status, WNOHANG) == child) break;
        } else if (t_now - t_start >= duration_s) {
            break;
        }
    }

    if (child > 0) {
        int status = 0;
        waitpid(child, &status, 0);
    }
    if (csv) fclose(csv);

    getrusage(RUSAGE_SELF, &ru1);
    double wall = mono_sec() - t_start;
    double self_cpu_ms = ((ru1.ru_utime.tv_sec - ru0.ru_utime.tv_sec) + (ru1.ru_stime.tv_sec - ru0.ru_stime.tv_sec)) * 1000.0 +
                         ((ru1.ru_utime.tv_usec - ru0.ru_utime.tv_usec) + (ru1.ru_stime.tv_usec - ru0.ru_stime.tv_usec)) / 1000.0;
    double self_cpu_pct = wall > 1e-3 ? (self_cpu_ms / 10.0) / wall : 0.0;

    if (n_samp > 0) {
        double *arr_cpu = malloc((size_t)n_samp * sizeof(double));
        double *arr_isp = malloc((size_t)n_samp * sizeof(double));
        double *arr_rgavenc = malloc((size_t)n_samp * sizeof(double));
        double *arr_dmabuf = malloc((size_t)n_samp * sizeof(double));
        int dmc_min = 999999, dmc_max = 0, ispclk_max = 0;
        read_dmc_residency(&end_dmc_res);
        int total_dmc_trans = end_dmc_res.transitions - start_dmc_trans;
        uint64_t d_low  = (end_dmc_res.ms_low  >= start_dmc_res.ms_low)  ? (end_dmc_res.ms_low  - start_dmc_res.ms_low)  : 0;
        uint64_t d_mid  = (end_dmc_res.ms_mid  >= start_dmc_res.ms_mid)  ? (end_dmc_res.ms_mid  - start_dmc_res.ms_mid)  : 0;
        uint64_t d_high = (end_dmc_res.ms_high >= start_dmc_res.ms_high) ? (end_dmc_res.ms_high - start_dmc_res.ms_high) : 0;
        uint64_t d_sum  = d_low + d_mid + d_high;
        double dmc_mid_pct  = d_sum ? (100.0 * (double)d_mid  / (double)d_sum) : 0.0;
        double dmc_high_pct = d_sum ? (100.0 * (double)d_high / (double)d_sum) : 0.0;
        double dmabuf_peak = 0.0, temp_max = 0.0, cma_max = 0.0;

        for (int i = 0; i < n_samp; i++) {
            arr_cpu[i] = samps[i].cpu_tot;
            arr_isp[i] = samps[i].irq_isp_s;
            arr_rgavenc[i] = samps[i].irq_rgavenc_s;
            arr_dmabuf[i] = samps[i].dmabuf_mb;
            if (samps[i].dmc_mhz < dmc_min) dmc_min = samps[i].dmc_mhz;
            if (samps[i].dmc_mhz > dmc_max) dmc_max = samps[i].dmc_mhz;
            if (samps[i].isp0_clk > ispclk_max) ispclk_max = samps[i].isp0_clk;
            if (samps[i].dmabuf_peak_mb > dmabuf_peak) dmabuf_peak = samps[i].dmabuf_peak_mb;
            if (samps[i].temp_c > temp_max) temp_max = samps[i].temp_c;
            if (samps[i].cma_used_mb > cma_max) cma_max = samps[i].cma_used_mb;
        }

        double cpu_p50 = percentile(arr_cpu, n_samp, 50);
        double cpu_p95 = percentile(arr_cpu, n_samp, 95);
        double isp_p50 = percentile(arr_isp, n_samp, 50);
        double isp_p95 = percentile(arr_isp, n_samp, 95);
        double rgavenc_p95 = percentile(arr_rgavenc, n_samp, 95);
        double dmabuf_p95 = percentile(arr_dmabuf, n_samp, 95);

        /* Compute steady-state memory/DMABUF drift slope (MiB/s) over middle 60% samples */
        double dmabuf_slope = 0.0, memavail_slope = 0.0;
        int i0 = n_samp / 5, i1 = (n_samp * 4) / 5;
        if (i1 - i0 >= 4) {
            double sx = 0, sy1 = 0, sy2 = 0, sxx = 0, sxy1 = 0, sxy2 = 0;
            int cnt = i1 - i0;
            for (int i = i0; i < i1; i++) {
                double x = samps[i].t_sec;
                sx += x; sy1 += samps[i].dmabuf_mb; sy2 += samps[i].mem_avail_mb;
                sxx += x * x; sxy1 += x * samps[i].dmabuf_mb; sxy2 += x * samps[i].mem_avail_mb;
            }
            double denom = cnt * sxx - sx * sx;
            if (fabs(denom) > 1e-9) {
                dmabuf_slope   = (cnt * sxy1 - sx * sy1) / denom;
                memavail_slope = (cnt * sxy2 - sx * sy2) / denom;
            }
        }

        printf("\n=== FrameScope v%s Summary (%d samples, wall=%.2fs) ===\n", FRAMESCOPE_VER, n_samp, wall);
        printf("  CPU Total%%   : P50=%.1f%%  P95=%.1f%%\n", cpu_p50, cpu_p95);
        printf("  Media IRQ/s  : RKISP P50=%.1f P95=%.1f (Max_clk=%d MHz) | RGA/VENC/AVSP P95=%.1f\n",
               isp_p50, isp_p95, ispclk_max, rgavenc_p95);
        printf("  DMC DDR Freq : gov=%s sys=%s min=%d MHz max=%d MHz trans=%d | residency: 780M=%.1f%% 1332M=%.1f%%\n",
               dmc_gov, dmc_sys_st, dmc_min, dmc_max, total_dmc_trans, dmc_mid_pct, dmc_high_pct);
        if (alsa_active_samples > 0 || alsa_xrun_hits > 0)
            printf("  ALSA Capture : active_samples=%d/%d  xrun_hits=%d  delay_max=%ld frames\n",
                   alsa_active_samples, n_samp, alsa_xrun_hits, alsa_delay_max);
        printf("  Memory/DMA   : CMA_used_max=%.2f MiB  DMABUF_P95=%.2f MiB  DMABUF_Peak=%.1f MiB\n",
               cma_max, dmabuf_p95, dmabuf_peak);
        printf("  Leak Slope   : dmabuf=%+.4f MiB/s  mem_avail=%+.4f MiB/s (steady-state OLS)\n",
               dmabuf_slope, memavail_slope);
        printf("  Thermal      : max=%.1f C\n", temp_max);
        printf("  Self-Overhead: cpu=%.2f ms (%.2f%% of 1 core), max_rss=%ld KiB\n",
               self_cpu_ms, self_cpu_pct, ru1.ru_maxrss);

        int assert_failed = 0;
        if (assert_max_cpu >= 0.0) {
            int ok = (cpu_p95 <= assert_max_cpu);
            printf("  [ASSERT %s] cpu_p95=%.2f%% <= %.2f%%\n", ok ? "PASS" : "FAIL", cpu_p95, assert_max_cpu);
            if (!ok) assert_failed = 1;
        }
        if (assert_min_isp >= 0.0) {
            int ok = (isp_p95 >= assert_min_isp);
            printf("  [ASSERT %s] rkisp_irq_p95=%.2f >= %.2f\n", ok ? "PASS" : "FAIL", isp_p95, assert_min_isp);
            if (!ok) assert_failed = 1;
        }
        if (assert_max_xrun >= 0) {
            int ok = (alsa_xrun_hits <= assert_max_xrun);
            printf("  [ASSERT %s] alsa_xrun_hits=%d <= %d\n", ok ? "PASS" : "FAIL", alsa_xrun_hits, assert_max_xrun);
            if (!ok) assert_failed = 1;
        }
        if (assert_max_dmabuf >= 0.0) {
            int ok = (dmabuf_p95 <= assert_max_dmabuf);
            printf("  [ASSERT %s] dmabuf_p95=%.2f MiB <= %.2f MiB\n", ok ? "PASS" : "FAIL", dmabuf_p95, assert_max_dmabuf);
            if (!ok) assert_failed = 1;
        }

        if (json_path) {
            FILE *jf = fopen(json_path, "w");
            if (jf) {
                fprintf(jf, "{\n"
                            "  \"samples\": %d,\n"
                            "  \"wall_s\": %.3f,\n"
                            "  \"cpu_p50\": %.2f,\n"
                            "  \"cpu_p95\": %.2f,\n"
                            "  \"rkisp_irq_p50\": %.2f,\n"
                            "  \"rkisp_irq_p95\": %.2f,\n"
                            "  \"rgavenc_irq_p95\": %.2f,\n"
                            "  \"isp_clk_max_mhz\": %d,\n"
                            "  \"dmc_min_mhz\": %d,\n"
                            "  \"dmc_max_mhz\": %d,\n"
                            "  \"dmc_transitions\": %d,\n"
                            "  \"dmc_mid780_pct\": %.1f,\n"
                            "  \"dmc_high1332_pct\": %.1f,\n"
                            "  \"alsa_xrun_hits\": %d,\n"
                            "  \"alsa_delay_max\": %ld,\n"
                            "  \"cma_used_max_mb\": %.2f,\n"
                            "  \"dmabuf_p95_mb\": %.2f,\n"
                            "  \"dmabuf_peak_mb\": %.1f,\n"
                            "  \"dmabuf_slope_mb_s\": %.4f,\n"
                            "  \"mem_avail_slope_mb_s\": %.4f,\n"
                            "  \"temp_max_c\": %.2f,\n"
                            "  \"self_cpu_pct\": %.3f,\n"
                            "  \"self_rss_kb\": %ld\n"
                            "}\n",
                        n_samp, wall, cpu_p50, cpu_p95, isp_p50, isp_p95, rgavenc_p95, ispclk_max,
                        dmc_min, dmc_max, total_dmc_trans, dmc_mid_pct, dmc_high_pct,
                        alsa_xrun_hits, alsa_delay_max, cma_max, dmabuf_p95, dmabuf_peak,
                        dmabuf_slope, memavail_slope,
                        temp_max, self_cpu_pct, ru1.ru_maxrss);
                fclose(jf);
            }
        }
        free(arr_cpu);
        free(arr_isp);
        free(arr_rgavenc);
        free(arr_dmabuf);
        if (assert_failed) { free(samps); return 2; }
    }

    free(samps);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "boot-snap") == 0)
        return run_boot_snap(argc - 2, argv + 2);
    if (argc >= 2 && strcmp(argv[1], "diff") == 0)
        return run_diff(argc - 2, argv + 2);
    if (argc >= 2 && strcmp(argv[1], "monitor") == 0)
        return run_monitor(argc - 2, argv + 2);
    return run_monitor(argc - 1, argv + 1);
}
