/* arm_glue.c -- the console's side of the port: remix.ini, remix.log, the crash report, the way out (Home held for a
 * second), the clock speeds, and main(). The window and GL context are in arm_window.c, the pads in kos_maple_arm.c,
 * the sound in aica/aica_mixer_arm.c. */
#define _GNU_SOURCE
#include <dirent.h>
#include <sys/prctl.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "arm_glue.h"
#include "arm_window.h"

int main(int argc, char **argv);

/* ---- ini: "key=value" lines or bare words ("depth16 rgb565", "renderwidth 640"), '#' comments */
static struct { char key[32]; char val[64]; } sIni[48];
static int sIniN, sIniDone;

static void ini_load(void)
{
    FILE *f;
    char line[160];

    if (sIniDone)
        return;
    sIniDone = 1;
    f = fopen("remix.ini", "r");
    if (!f)
        return;
    while (fgets(line, sizeof(line), f) && sIniN < 48)
    {
        char *eq, *e;

        if (line[0] == '#' || line[0] == ';' || line[0] == '[')
            continue;
        eq = strchr(line, '=');
        if (!eq)
        {
            /* bare words: "depth16 rgb565" (each is 1), or "renderwidth 640" (a word and the number after it) */
            char *tok = strtok(line, " \t\r\n");

            while (tok && sIniN < 48)
            {
                char *nx = strtok(NULL, " \t\r\n");

                snprintf(sIni[sIniN].key, sizeof(sIni[0].key), "%s", tok);
                if (nx && (nx[0] == '-' || (nx[0] >= '0' && nx[0] <= '9')))
                {
                    snprintf(sIni[sIniN].val, sizeof(sIni[0].val), "%s", nx);
                    nx = strtok(NULL, " \t\r\n");
                }
                else
                    snprintf(sIni[sIniN].val, sizeof(sIni[0].val), "1");
                sIniN++;
                tok = nx;
            }
            continue;
        }
        *eq++ = 0;
        for (e = eq + strlen(eq); e > eq && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ');)
            *--e = 0;
        while (*eq == ' ')
            eq++;
        snprintf(sIni[sIniN].key, sizeof(sIni[0].key), "%s", line);
        snprintf(sIni[sIniN].val, sizeof(sIni[0].val), "%s", eq);
        sIniN++;
    }
    fclose(f);
}

int arm_cfg_int(const char *key, int def)
{
    int i;

    ini_load();
    for (i = 0; i < sIniN; i++)
        if (strcmp(sIni[i].key, key) == 0)
            return atoi(sIni[i].val);
    return def;
}

/* ---- the log: written by a background thread (a write to the SD card can take tens of milliseconds, and a frame
 * that logged would be a late one); the last run is kept as remix.prev.log */
static FILE *sLog;
static char sRing[65536], sOut[65536];
static size_t sRingLen;
static pthread_mutex_t sRingMu = PTHREAD_MUTEX_INITIALIZER;
static int sFlusher;

void arm_log_flush(void)
{
    size_t n;

    if (!sLog)
        return;
    if (pthread_mutex_trylock(&sRingMu) != 0)
        return;
    n = sRingLen;
    memcpy(sOut, sRing, n);
    sRingLen = 0;
    pthread_mutex_unlock(&sRingMu);
    if (n)
    {
        ssize_t w = write(fileno(sLog), sOut, n);
        (void)w;
    }
}

static void *log_thread(void *arg)
{
    (void)arg;
    for (;;)
    {
        usleep(300000);
        pthread_mutex_lock(&sRingMu);
        pthread_mutex_unlock(&sRingMu);
        arm_log_flush();
    }
    return NULL;
}

void arm_log(const char *fmt, ...)
{
    char tmp[1100];
    int n;
    va_list ap;

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n >= (int)sizeof(tmp))
        n = sizeof(tmp) - 1;
    if (!sLog)
    {
        fwrite(tmp, 1, (size_t)n, stderr);
        return;
    }
    pthread_mutex_lock(&sRingMu);
    if (sRingLen + (size_t)n <= sizeof(sRing))
    {
        memcpy(sRing + sRingLen, tmp, (size_t)n);
        sRingLen += (size_t)n;
    }
    pthread_mutex_unlock(&sRingMu);
    if (!sFlusher)
    {
        pthread_t th;

        sFlusher = 1;
        if (pthread_create(&th, NULL, log_thread, NULL) == 0)
            pthread_detach(th);
    }
}

/* ---- last PI DMA reads (dumped on a crash) */
static volatile unsigned g_dma_ring[64][3];
static volatile unsigned g_dma_n;
void remix_dma_note(unsigned rom, unsigned ram, unsigned size)
{
    unsigned i = g_dma_n++ & 63;
    g_dma_ring[i][0] = rom; g_dma_ring[i][1] = ram; g_dma_ring[i][2] = size;
}

/* ---- last heap allocations (syTaskmanMalloc), dumped on a crash */
static volatile unsigned g_alloc_ring[256][4];
static volatile unsigned g_alloc_n;
void remix_alloc_note(unsigned size, unsigned align, unsigned ret, unsigned ra)
{
    unsigned i = g_alloc_n++ & 255;
    g_alloc_ring[i][0] = size; g_alloc_ring[i][1] = align; g_alloc_ring[i][2] = ret; g_alloc_ring[i][3] = ra;
}

/* the N64 registers of the running game thread (as of its last call) and the N64's memory, for the crash report */
__thread uint32_t *remix_cur_regs;
uint8_t *remix_rdram;

/* ---- crash report: where it died (addresses; the unstripped build resolves them) */
static void crash_handler(int sig, siginfo_t *si, void *uc_)
{
    ucontext_t *uc = (ucontext_t *)uc_;
    char b[320];
    unsigned long *sp = (unsigned long *)uc->uc_mcontext.arm_sp, *p;
    int n, i = 0;

    arm_log_flush();
    n = snprintf(b, sizeof(b), "\nCRASH: signal %d code %d addr %p\n", sig, si->si_code, si->si_addr);
    write(2, b, (size_t)n);
    n = snprintf(b, sizeof(b), "CRASH: pc=%08lx lr=%08lx sp=%08lx fp=%08lx cpsr=%08lx main=%p\n",
                 uc->uc_mcontext.arm_pc, uc->uc_mcontext.arm_lr, uc->uc_mcontext.arm_sp, uc->uc_mcontext.arm_fp,
                 uc->uc_mcontext.arm_cpsr, (void *)&main);
    write(2, b, (size_t)n);
    {   /* real call chain from the frame pointers (offsets from main, symbolize with llvm-addr2line on the unstripped binary) */
        unsigned long *f = (unsigned long *)uc->uc_mcontext.arm_fp; int k;
        n = snprintf(b, sizeof(b), "CRASH: chain: %08lx %08lx", (unsigned long)uc->uc_mcontext.arm_pc - (unsigned long)&main, (unsigned long)uc->uc_mcontext.arm_lr - (unsigned long)&main);
        write(2, b, (size_t)n);
        for (k = 0; k < 40 && f && ((unsigned long)f & 3) == 0 && (unsigned long)f > (unsigned long)sp && (unsigned long)f < (unsigned long)sp + 0x200000; k++)
        {
            n = snprintf(b, sizeof(b), " %08lx", f[1] - (unsigned long)&main);
            write(2, b, (size_t)n);
            if (f[0] <= (unsigned long)f) break;
            f = (unsigned long *)f[0];
        }
        write(2, "\n", 1);
    }
    n = snprintf(b, sizeof(b), "CRASH: r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx r5=%08lx r6=%08lx r7=%08lx r8=%08lx r9=%08lx r10=%08lx\n",
                 uc->uc_mcontext.arm_r0, uc->uc_mcontext.arm_r1, uc->uc_mcontext.arm_r2, uc->uc_mcontext.arm_r3,
                 uc->uc_mcontext.arm_r4, uc->uc_mcontext.arm_r5, uc->uc_mcontext.arm_r6, uc->uc_mcontext.arm_r7,
                 uc->uc_mcontext.arm_r8, uc->uc_mcontext.arm_r9, uc->uc_mcontext.arm_r10);
    write(2, b, (size_t)n);
    if (remix_cur_regs)
    {
        int k;

        for (k = 0; k < 32; k += 8)
        {
            const uint32_t *r = remix_cur_regs + k;
            n = snprintf(b, sizeof(b), "CRASH: n64 r%-2d %08x %08x %08x %08x %08x %08x %08x %08x\n", k, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
            write(2, b, (size_t)n);
            arm_log("%s", b);
        }
    }
    if (remix_rdram && getenv("REMIX_CRASHDUMP"))
    {
        int fd = open("crash_rdram.bin", O_CREAT | O_TRUNC | O_WRONLY, 0644);
        if (fd >= 0) { ssize_t w = write(fd, remix_rdram, 8 << 20); (void)w; close(fd); }
    }
    {
        unsigned total = g_dma_n, k;
        n = snprintf(b, sizeof(b), "CRASH: last DMAs (rom ram size), newest first, total %u:\n", total);
        write(2, b, (size_t)n);
        arm_log("%s", b);
        for (k = 0; k < 12 && k < total; k++)
        {
            unsigned idx = (total - 1 - k) & 63;
            n = snprintf(b, sizeof(b), "CRASH: dma %08x %08x %08x\n", g_dma_ring[idx][0], g_dma_ring[idx][1], g_dma_ring[idx][2]);
            write(2, b, (size_t)n);
            arm_log("%s", b);
        }
        total = g_alloc_n;
        arm_log("CRASH: last allocs (size align ret ra), newest first, total %u:\n", total);
        for (k = 0; k < 110 && k < total; k++)
        {
            unsigned idx = (total - 1 - k) & 255;
            arm_log("CRASH: alloc %08x %08x %08x %08x\n", g_alloc_ring[idx][0], g_alloc_ring[idx][1], g_alloc_ring[idx][2], g_alloc_ring[idx][3]);
        }
        arm_log_flush();
    }
    n = snprintf(b, sizeof(b), "CRASH: stack:");
    write(2, b, (size_t)n);
    for (p = sp; p < sp + 4096 && i < 48; p++)
    {
        unsigned long v = *p;

        if (v >= ((unsigned long)&main > 0x1000000 ? (unsigned long)&main - 0x1000000 : 0x10000) && v < (unsigned long)&main + 0x1000000 && (v & 1) == 0 && v > 0x10000)
        {
            n = snprintf(b, sizeof(b), " %08lx", v);
            write(2, b, (size_t)n);
            i++;
        }
    }
    write(2, "\n", 1);

    _exit(128 + sig);
}

/* REMIX_SAMPLE=1: every 2 s ask each thread where it is (debug aid; read the pcs with addr2line on the unstripped exe) */
#include <dirent.h>
#include <sys/syscall.h>
#include <pthread.h>
extern void remix_ring_dump(const char *name);
static volatile int g_sample_round;
static void sample_handler(int sig, siginfo_t *si, void *uc_)
{
    ucontext_t *uc = (ucontext_t *)uc_;
    (void)sig; (void)si;
    void *bt[24];
    int n, i;
    char line[400];
    int len;

    n = 0;
    {
        unsigned long fp = uc->uc_mcontext.arm_fp, sp = uc->uc_mcontext.arm_sp;

        bt[n++] = (void *)uc->uc_mcontext.arm_lr;
        while (n < 24 && fp > sp && fp - sp < 0x100000 && !(fp & 3))
        {
            unsigned long *f = (unsigned long *)fp;

            bt[n++] = (void *)f[1];
            if (f[0] <= fp)
                break;
            fp = f[0];
        }
    }
    char nm[20] = "?";
    prctl(PR_GET_NAME, (unsigned long)nm, 0, 0, 0);
    len = snprintf(line, sizeof(line), "SAMPLE %s pc=%08lx bt:", nm, uc->uc_mcontext.arm_pc);
    for (i = 0; i < n && len < (int)sizeof(line) - 12; i++)
        len += snprintf(line + len, sizeof(line) - len, " %lx", (unsigned long)bt[i]);
    arm_log("%s\n", line);
    if (g_sample_round == 8)
        remix_ring_dump(nm);
}
static void *sample_thread(void *a)
{
    struct sigaction sa;
    (void)a;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sample_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGUSR2, &sa, NULL);
    if (getenv("REMIX_SAMPLE_DELAY"))
        sleep(atoi(getenv("REMIX_SAMPLE_DELAY")));
    for (int round = 0; round < (getenv("REMIX_SAMPLE_DELAY") ? 1000 : 12); round++)
    {
        DIR *d;
        struct dirent *e;

        sleep(getenv("REMIX_SAMPLE_DELAY") ? 10 : 2);
        g_sample_round = round;
        arm_log("SAMPLE ----\n");
        d = opendir("/proc/self/task");
        while (d && (e = readdir(d)))
        {
            long tid = atol(e->d_name);
            if (tid > 0 && tid != (long)syscall(SYS_gettid))
                syscall(SYS_tgkill, getpid(), tid, SIGUSR2);
        }
        if (d)
            closedir(d);
    }
    return NULL;
}
/* called by the heartbeat when no display lists arrive any more: log where every thread is, once per call */
void arm_sample_now(void)
{
    struct sigaction sa;
    DIR *d;
    struct dirent *e;

    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sample_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGUSR2, &sa, NULL);
    g_sample_round = 0;
    arm_log("SAMPLE ---- (stall)\n");
    d = opendir("/proc/self/task");
    while (d && (e = readdir(d)))
    {
        long tid = atol(e->d_name);
        if (tid > 0 && tid != (long)syscall(SYS_gettid))
            syscall(SYS_tgkill, getpid(), tid, SIGUSR2);
    }
    if (d)
        closedir(d);
}
/* sigaltstack is per thread: without one a stack overflow in a game thread kills the process with no report */
void arm_thread_altstack(void)
{
    stack_t ss;

    ss.ss_sp = malloc(65536);
    ss.ss_size = 65536;
    ss.ss_flags = 0;
    if (ss.ss_sp)
        sigaltstack(&ss, NULL);
}
static void crash_install(void)
{
    static char altstack[65536];
    stack_t ss;
    struct sigaction sa;

    ss.ss_sp = altstack;
    ss.ss_size = sizeof(altstack);
    ss.ss_flags = 0;
    sigaltstack(&ss, NULL);
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    if (getenv("REMIX_SAMPLE") || arm_cfg_int("sample", 0))
    {
        pthread_t t;
        pthread_create(&t, NULL, sample_thread, NULL);
    }
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
}

static void log_open(void)
{
    rename("remix.log", "remix.prev.log");
    sLog = fopen("remix.log", "w");
    if (!sLog)
        return;
    setvbuf(sLog, NULL, _IOLBF, 0);
    dup2(fileno(sLog), 1);
    dup2(fileno(sLog), 2);
    setvbuf(stdout, NULL, _IOLBF, 0);
    arm_log("Smash Remix console port, build fix47\n");
    crash_install();
}

uint64_t arm_now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* how long the start takes, step by step */
void arm_boot_mark(const char *what)
{
    static uint64_t t0;
    uint64_t t = arm_now_ms();

    if (!t0)
        t0 = t;
    arm_log("boot: %5.2f s: %s\n", (double)(t - t0) / 1000.0, what);
}

void arm_exit_now(void)
{
    static int quitting;

    if (__atomic_exchange_n(&quitting, 1, __ATOMIC_ACQ_REL))    /* another thread is already at it */
        for (;;)
            pause();
    arm_window_quit();
    arm_audio_quit();
    arm_perf_restore();
    arm_log("exit\n");
    arm_log_flush();
    _exit(0);
}

/* ---- the SH-4 runs the game with its FPU flushing denormals to zero (FPSCR.DN); the VFP's FZ bit is the same rule
 * for single precision. Every thread that runs game code calls this. */
void arm_fpu_setup(void)
{
    unsigned int fpscr;

    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    fpscr |= 1u << 24;      /* FZ */
    __asm__ volatile("vmsr fpscr, %0" : : "r"(fpscr));
}

/* ---- Home: every input node with KEY_HOME (the console's button) or a pad's BTN_MODE is read directly */
#define MAX_EV 12
static int sEv[MAX_EV], sEvN, sEvScanned, sHomeDown;
static uint64_t sHomeSince;
volatile uint64_t arm_pad_guide_ms;

static int bit(const unsigned long *a, int n)
{
    return (a[n / (8 * sizeof(long))] >> (n % (8 * sizeof(long)))) & 1;
}

static void ev_scan(void)
{
    DIR *d;
    struct dirent *de;

    sEvScanned = 1;
    d = opendir("/dev/input");
    if (!d)
        return;
    while ((de = readdir(d)) != NULL && sEvN < MAX_EV)
    {
        char path[96];
        unsigned long keys[(KEY_MAX + 8 * sizeof(long)) / (8 * sizeof(long))];
        int fd;

        if (strncmp(de->d_name, "event", 5) != 0)
            continue;
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        memset(keys, 0, sizeof(keys));
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) >= 0 && (bit(keys, KEY_HOME) || bit(keys, BTN_MODE)))
            sEv[sEvN++] = fd;
        else
            close(fd);
    }
    closedir(d);
    arm_log("home: %d input device(s) with a Home/Mode key\n", sEvN);
}

void arm_home_poll(void)
{
    static int evHome;
    uint64_t t = arm_now_ms();
    int i, homeNow;

    if (!sEvScanned)
        ev_scan();
    for (i = 0; i < sEvN; i++)
    {
        struct input_event ie[16];
        ssize_t n;

        while ((n = read(sEv[i], ie, sizeof(ie))) > 0)
        {
            int k, cnt = (int)(n / (ssize_t)sizeof(ie[0]));

            for (k = 0; k < cnt; k++)
                if (ie[k].type == EV_KEY && (ie[k].code == KEY_HOME || ie[k].code == BTN_MODE))
                    evHome = ie[k].value ? 1 : 0;
        }
    }
    homeNow = evHome || (arm_pad_guide_ms && t - arm_pad_guide_ms < 150);
    if (homeNow && !sHomeDown)
    {
        sHomeSince = t;
        arm_log("home down (%s)\n", evHome ? "evdev" : "pad");
    }
    sHomeDown = homeNow;
    if (sHomeDown && t - sHomeSince >= 1000)
    {
        arm_log("home held: quitting\n");
        arm_exit_now();
    }
}

void arm_frame_presented(void)
{
    static uint64_t report;
    static int frames;
    uint64_t t = arm_now_ms();

    frames++;
    if (!report)
        report = t;
    if (t - report >= 10000)
    {
        arm_log("video: %.1f frames/s over the last %.0f s\n", frames * 1000.0 / (double)(t - report), (double)(t - report) / 1000.0);
        frames = 0;
        report = t;
    }
}

/* ---- clock speeds: logged at start, and (remix.ini perf=1) the CPU and GPU governors set to "performance" while the
 * game runs, put back on exit */
static struct { char path[160]; char value[64]; } sSaved[16];
static int sSavedN;

static void read_small(const char *p, char *out, size_t n)
{
    FILE *f = fopen(p, "r");
    size_t k;

    out[0] = 0;
    if (!f)
        return;
    k = fread(out, 1, n - 1, f);
    out[k] = 0;
    fclose(f);
    while (k && (out[k - 1] == '\n' || out[k - 1] == ' '))
        out[--k] = 0;
}

static int write_small(const char *p, const char *v)
{
    FILE *f = fopen(p, "w");
    int ok;

    if (!f)
        return 0;
    ok = fputs(v, f) >= 0;
    return (fclose(f) == 0) && ok;
}

static void describe(const char *what)
{
    glob_t g;
    size_t i;
    char gov[64], cur[64], mn[64], mx[64], p[200];

    if (glob("/sys/devices/system/cpu/cpu[0-9]*/cpufreq", 0, NULL, &g) == 0)
    {
        for (i = 0; i < g.gl_pathc; i++)
        {
            snprintf(p, sizeof(p), "%s/scaling_governor", g.gl_pathv[i]); read_small(p, gov, sizeof(gov));
            snprintf(p, sizeof(p), "%s/scaling_cur_freq", g.gl_pathv[i]); read_small(p, cur, sizeof(cur));
            snprintf(p, sizeof(p), "%s/scaling_min_freq", g.gl_pathv[i]); read_small(p, mn, sizeof(mn));
            snprintf(p, sizeof(p), "%s/scaling_max_freq", g.gl_pathv[i]); read_small(p, mx, sizeof(mx));
            arm_log("perf: %s %s: governor %s, now %s kHz (limits %s..%s)\n", what, g.gl_pathv[i], gov, cur, mn, mx);
        }
    }
    globfree(&g);
    if (glob("/sys/class/devfreq/*", 0, NULL, &g) == 0)
    {
        for (i = 0; i < g.gl_pathc; i++)
        {
            snprintf(p, sizeof(p), "%s/governor", g.gl_pathv[i]); read_small(p, gov, sizeof(gov));
            snprintf(p, sizeof(p), "%s/cur_freq", g.gl_pathv[i]); read_small(p, cur, sizeof(cur));
            snprintf(p, sizeof(p), "%s/min_freq", g.gl_pathv[i]); read_small(p, mn, sizeof(mn));
            snprintf(p, sizeof(p), "%s/max_freq", g.gl_pathv[i]); read_small(p, mx, sizeof(mx));
            arm_log("perf: %s %s: governor %s, now %s Hz (limits %s..%s)\n", what, g.gl_pathv[i], gov, cur, mn, mx);
        }
    }
    globfree(&g);
}

static void force(const char *dir, const char *govFile, const char *availFile)
{
    char gov[200], av[200], old[64], avail[256];

    snprintf(gov, sizeof(gov), "%s/%s", dir, govFile);
    snprintf(av, sizeof(av), "%s/%s", dir, availFile);
    read_small(gov, old, sizeof(old));
    read_small(av, avail, sizeof(avail));
    if (!old[0] || sSavedN >= 16)
        return;
    if (strstr(avail, "performance") && write_small(gov, "performance"))
    {
        snprintf(sSaved[sSavedN].path, sizeof(sSaved[0].path), "%s", gov);
        snprintf(sSaved[sSavedN].value, sizeof(sSaved[0].value), "%s", old);
        sSavedN++;
        arm_log("perf: %s set to performance (was %s)\n", gov, old);
    }
    else
        arm_log("perf: %s: no change (available: %s)\n", gov, avail);
}

void arm_perf_restore(void)
{
    int i;

    for (i = 0; i < sSavedN; i++)
        write_small(sSaved[i].path, sSaved[i].value);
    sSavedN = 0;
}

void arm_perf_start(void)
{
    glob_t g;
    size_t i;

    describe("at start");
    if (!arm_cfg_int("perf", 0))
        return;
    if (glob("/sys/devices/system/cpu/cpu[0-9]*/cpufreq", 0, NULL, &g) == 0)
        for (i = 0; i < g.gl_pathc; i++)
            force(g.gl_pathv[i], "scaling_governor", "scaling_available_governors");
    globfree(&g);
    if (glob("/sys/class/devfreq/*", 0, NULL, &g) == 0)
        for (i = 0; i < g.gl_pathc; i++)
            force(g.gl_pathv[i], "governor", "available_governors");
    globfree(&g);
    describe("after");
    atexit(arm_perf_restore);
}

/* every 10 s: the speeds the chips really run at, and each thread's share of a core (where the CPU goes) */
void arm_perf_tick(void)
{
    static uint64_t last, prevNow;
    static struct { int tid; long ticks; } prev[64];
    static int prevN;
    uint64_t now = arm_now_ms();
    glob_t g;
    size_t i;
    char s[256] = "", v[64], p[200];
    DIR *d;
    struct dirent *e;
    char line[512];
    double secs;
    long hz = sysconf(_SC_CLK_TCK);
    int newN = 0;
    typeof(prev) cur;

    if (!last)
        last = now;
    if (now - last < 10000)
        return;
    last = now;
    if (glob("/sys/devices/system/cpu/cpu[0-9]*/cpufreq", 0, NULL, &g) == 0)
        for (i = 0; i < g.gl_pathc; i++)
        {
            snprintf(p, sizeof(p), "%s/scaling_cur_freq", g.gl_pathv[i]);
            read_small(p, v, sizeof(v));
            snprintf(s + strlen(s), sizeof(s) - strlen(s), " cpu %skHz", v);
        }
    globfree(&g);
    if (glob("/sys/class/devfreq/*", 0, NULL, &g) == 0)
        for (i = 0; i < g.gl_pathc; i++)
        {
            snprintf(p, sizeof(p), "%s/cur_freq", g.gl_pathv[i]);
            read_small(p, v, sizeof(v));
            snprintf(s + strlen(s), sizeof(s) - strlen(s), " gpu/bus %sHz", v);
        }
    globfree(&g);
    arm_log("perf: speeds now:%s\n", s);
    secs = prevNow ? (double)(now - prevNow) / 1000.0 : 0;
    line[0] = 0;
    d = opendir("/proc/self/task");
    if (d)
    {
        while ((e = readdir(d)) != NULL && newN < 64)
        {
            int tid = atoi(e->d_name), k;
            char buf[512], name[32] = "?", *rp, *lp;
            FILE *f;
            long ut, st, old = 0;
            size_t n;

            if (tid <= 0)
                continue;
            snprintf(p, sizeof(p), "/proc/self/task/%d/stat", tid);
            f = fopen(p, "r");
            if (!f)
                continue;
            n = fread(buf, 1, sizeof(buf) - 1, f);
            buf[n] = 0;
            fclose(f);
            rp = strrchr(buf, ')');
            lp = strchr(buf, '(');
            if (!rp || !lp)
                continue;
            snprintf(name, sizeof(name), "%.*s", (int)(rp - lp - 1) < 15 ? (int)(rp - lp - 1) : 15, lp + 1);
            if (sscanf(rp + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", &ut, &st) != 2)
                continue;
            cur[newN].tid = tid;
            cur[newN].ticks = ut + st;
            newN++;
            for (k = 0; k < prevN; k++)
                if (prev[k].tid == tid)
                    old = prev[k].ticks;
            if (secs > 0 && ut + st - old > 0)
                snprintf(line + strlen(line), sizeof(line) - strlen(line), " %s %.0f%%", name,
                         (double)(ut + st - old) * 100.0 / hz / secs);
        }
        closedir(d);
    }
    memcpy(prev, cur, sizeof(cur[0]) * (size_t)newN);
    prevN = newN;
    prevNow = now;
    if (line[0])
        arm_log("perf: cpu share of one core, by thread:%s\n", line);
}

/* ================================================================ main */

int remix_main(int argc, char **argv);

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--hold-screen") == 0)
        return arm_hold_screen(argc, argv);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    log_open();
    arm_boot_mark("start");
    arm_fpu_setup();
    arm_perf_start();
    return remix_main(argc, argv);
}
int g_c1cs; uint32_t g_hi, g_lo;  /* see tools/recomp/fixlocals.py */

/* an indirect call came back with a different stack pointer (see CALL_IND) */
void arm_sp_mismatch(unsigned target, unsigned sp_before, unsigned sp_after)
{
    static int n;

    if (n < 40)
    {
        n++;
        arm_log("SPFIX: indirect call to %08x returned with sp %08x (was %08x)\n", target, sp_after, sp_before);
    }
}
