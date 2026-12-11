/*
 * framescope.c - Zero-Dependency Embedded Linux Kernel Observability Tool for RV1126B
 *
 * Samples multi-subsystem kernel telemetry at fixed intervals (or while running
 * a target workload) with <1% single-core CPU self-overhead:
 *   - CPU & Scheduler (/proc/stat): total/user/sys/irq/softirq/iowait %, ctxt/s
 *   - Media Hardware IRQs (/proc/interrupts): rkcifhw, rkisp_hw, rkvpss_hw, i2c3/4
 *   - RKISP Virtual Channels (/proc/rkisp-vir0, /proc/rkisp-vir1):
 *       clk_isp_core (MHz), live IRQ/s, ErrCnt, Frame loss, Delay
 *   - DMC / CPU Freq & Thermal (/sys/class/devfreq/dmc, cpufreq, thermal_zone0)
 *   - Memory, CMA & DMA-BUF (/proc/meminfo, /proc/rk_dmabuf/{size,peak})
 *
 * Outputs live tabular samples, optional CSV (-o file.csv), and compact JSON
 * summary (-j file.json) for A/B/A comparison across AVS, DMC, and kernel pruning.
 *
 * Usage:
 *   framescope [-i interval_ms] [-d duration_s] [-o out.csv] [-j summary.json] [-- cmd args...]
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_SAMPLES 4096

struct cpu_stat {
    uint64_t user, nice, sys, idle, iowait, irq, softirq, steal;
    uint64_t ctxt;
};

struct irq_stat {
    uint64_t rkcif;
    uint64_t rkisp;
    uint64_t rkvpss;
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
    double irq_cif_s, irq_isp_s, irq_vpss_s, irq_i2c_s;
    int isp0_clk, isp1_clk;
    double isp0_fps, isp1_fps;
    int isp0_loss, isp1_loss;
    int dmc_mhz, dmc_trans;
    int cpu_mhz;
    double temp_c;
    double mem_avail_mb, cma_used_mb, dmabuf_mb, dmabuf_peak_mb;
};

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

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

static int read_dmc_transitions(void)
{
    FILE *fp = fopen("/sys/class/devfreq/dmc/trans_stat", "r");
    if (!fp) return -1;
    char line[256];
    int trans = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "Total transition")) {
            const char *p = strchr(line, ':');
            if (p) trans = atoi(p + 1);
            break;
        }
    }
    fclose(fp);
    return trans;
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

int main(int argc, char **argv)
{
    int interval_ms = 250;
    double duration_s = 5.0;
    const char *csv_path = NULL;
    const char *json_path = NULL;
    int cmd_idx = -1;

    for (int i = 1; i < argc; i++) {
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
        } else {
            fprintf(stderr, "Usage: %s [-i ms] [-d sec] [-o csv] [-j json] [-- cmd args...]\n", argv[0]);
            return 1;
        }
    }
    if (interval_ms < 50) interval_ms = 50;

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    /* Optionally spawn child workload and monitor until child exits */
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
            fprintf(csv, "t_s,cpu_tot,cpu_sys,cpu_irq,cpu_sirq,ctxt_s,irq_cif_s,irq_isp_s,irq_vpss_s,irq_i2c_s,"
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
    int start_dmc_trans = read_dmc_transitions();
    int prev_dmc_trans = start_dmc_trans;

    struct sample *samps = calloc(MAX_SAMPLES, sizeof(struct sample));
    int n_samp = 0;

    double t_start = mono_sec();
    double t_prev = t_start;

    printf(" t(s) |  CPU%% (sys/irq/siq) |  ctxt/s | CIF/s ISP/s VPSS/s I2C/s | ISPclk | vir0/vir1 IRQ/s | DMC(MHz) |  Temp | CMA/DMABUF(MiB)\n");
    printf("------+---------------------+---------+--------------------------+--------+-----------------+----------+-------+----------------\n");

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

        s->irq_cif_s  = (double)(cur_irq.rkcif   - prev_irq.rkcif)   / dt;
        s->irq_isp_s  = (double)(cur_irq.rkisp   - prev_irq.rkisp)   / dt;
        s->irq_vpss_s = (double)(cur_irq.rkvpss  - prev_irq.rkvpss)  / dt;
        s->irq_i2c_s  = (double)(cur_irq.i2c_cam - prev_irq.i2c_cam) / dt;

        s->isp0_clk = cur_isp0.clk_mhz;
        s->isp1_clk = cur_isp1.clk_mhz;
        /* rkisp resets /proc/rkisp-virX Interrupt Cnt to 0 on STREAMON; guard against unsigned underflow */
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

        printf("%5.2f | %5.1f (%4.1f/%3.1f/%3.1f) | %7.0f | %5.0f %5.0f %6.0f %5.0f | %4dM | %6.1f / %6.1f | %4d (+%d) | %4.1fC | %4.1f / %5.1f\n",
               s->t_sec, s->cpu_tot, s->cpu_sys, s->cpu_irq, s->cpu_sirq,
               s->ctxt_s, s->irq_cif_s, s->irq_isp_s, s->irq_vpss_s, s->irq_i2c_s,
               s->isp0_clk, s->isp0_fps, s->isp1_fps, s->dmc_mhz, s->dmc_trans,
               s->temp_c, s->cma_used_mb, s->dmabuf_mb);
        fflush(stdout);

        if (csv) {
            fprintf(csv, "%.3f,%.2f,%.2f,%.2f,%.2f,%.1f,%.1f,%.1f,%.1f,%.1f,%d,%d,%.1f,%.1f,%d,%d,%d,%d,%d,%.2f,%.2f,%.2f,%.2f,%.2f\n",
                    s->t_sec, s->cpu_tot, s->cpu_sys, s->cpu_irq, s->cpu_sirq, s->ctxt_s,
                    s->irq_cif_s, s->irq_isp_s, s->irq_vpss_s, s->irq_i2c_s,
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
            pid_t w = waitpid(child, &status, WNOHANG);
            if (w == child) break;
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
        double *arr_dmabuf = malloc((size_t)n_samp * sizeof(double));
        int dmc_min = 999999, dmc_max = 0, ispclk_max = 0;
        int total_dmc_trans = read_dmc_transitions() - start_dmc_trans;
        double dmabuf_peak = 0.0, temp_max = 0.0, cma_max = 0.0;

        for (int i = 0; i < n_samp; i++) {
            arr_cpu[i] = samps[i].cpu_tot;
            arr_isp[i] = samps[i].irq_isp_s;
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
        double dmabuf_p95 = percentile(arr_dmabuf, n_samp, 95);

        printf("\n=== FrameScope Summary (%d samples, wall=%.2fs) ===\n", n_samp, wall);
        printf("  CPU Total%%   : P50=%.1f%%  P95=%.1f%%\n", cpu_p50, cpu_p95);
        printf("  RKISP IRQ/s  : P50=%.1f   P95=%.1f   Max_clk_isp_core=%d MHz\n", isp_p50, isp_p95, ispclk_max);
        printf("  DMC DDR Freq : min=%d MHz  max=%d MHz  transitions=%d\n", dmc_min, dmc_max, total_dmc_trans);
        printf("  Memory/DMA   : CMA_used_max=%.2f MiB  DMABUF_P95=%.2f MiB  DMABUF_Peak=%.1f MiB\n",
               cma_max, dmabuf_p95, dmabuf_peak);
        printf("  Thermal      : max=%.1f C\n", temp_max);
        printf("  Self-Overhead: cpu=%.2f ms (%.2f%% of 1 core), max_rss=%ld KiB\n",
               self_cpu_ms, self_cpu_pct, ru1.ru_maxrss);

        if (json_path) {
            FILE *jf = fopen(json_path, "w");
            if (jf) {
                fprintf(jf, "{\n"
                            "  \"samples\": %d, \"wall_s\": %.3f,\n"
                            "  \"cpu_p50\": %.2f, \"cpu_p95\": %.2f,\n"
                            "  \"rkisp_irq_p50\": %.2f, \"rkisp_irq_p95\": %.2f, \"isp_clk_max_mhz\": %d,\n"
                            "  \"dmc_min_mhz\": %d, \"dmc_max_mhz\": %d, \"dmc_transitions\": %d,\n"
                            "  \"cma_used_max_mb\": %.2f, \"dmabuf_p95_mb\": %.2f, \"dmabuf_peak_mb\": %.1f,\n"
                            "  \"temp_max_c\": %.2f, \"self_cpu_pct\": %.3f, \"self_rss_kb\": %ld\n"
                            "}\n",
                        n_samp, wall, cpu_p50, cpu_p95, isp_p50, isp_p95, ispclk_max,
                        dmc_min, dmc_max, total_dmc_trans, cma_max, dmabuf_p95, dmabuf_peak,
                        temp_max, self_cpu_pct, ru1.ru_maxrss);
                fclose(jf);
            }
        }
        free(arr_cpu);
        free(arr_isp);
        free(arr_dmabuf);
    }

    free(samps);
    return 0;
}
