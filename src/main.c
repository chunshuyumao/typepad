/* main.c — typepad: 打字即演奏
 *
 * 按键不产生音符，只产生能量；
 * 音乐由和声引擎在小节网格上生成。
 * 不停打字，音乐就不停；
 * 停下来思考，音乐退到背景里。
 */
#include <pipewire/pipewire.h>
#include <pipewire/main-loop.h>
#include <pipewire/keys.h>

/* SPA 的音频格式头在 PipeWire 1.4 前后不同，太奇葩了：
 *   < 1.4 : spa/param/audio/format.h      +  spa/param/audio/format-utils.h
 *   >=1.4 : spa/param/audio/raw.h         +  spa/param/audio/raw-utils.h
 */
#if defined(__has_include)
#  if __has_include(<spa/param/audio/raw.h>)
#    define TP_SPA_RAW 1
#  endif
#endif

#ifdef TP_SPA_RAW
#  include <spa/param/audio/raw.h>
#  include <spa/param/audio/raw-utils.h>
#else
#  include <spa/param/audio/format.h>
#  include <spa/param/audio/format-utils.h>
#endif
#include <spa/pod/builder.h>
#include <spa/param/param.h>

#include "tp.h"
#include "synth.h"
#include "engine.h"
#include "keys.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>

#define MAXF 8192

struct app {
    tp_synth  synth;
    tp_engine eng;
    tp_keys   keys;
    tp_shared sh;
    int       sr;

    struct pw_stream *stream;
    unsigned long consumed;
    float     tmpl[MAXF], tmpr[MAXF];
    double    start;
    int       quiet;
};

static struct pw_main_loop *g_ml = NULL;
static volatile sig_atomic_t g_quit = 0;

static void on_signal(int s) { (void)s; g_quit = 1; }

/* ------------------------------------------------------------------ */
/* 音频回调：拉走击键计数 -> 推进引擎 -> 渲染                          */
/* ------------------------------------------------------------------ */
static void on_process(void *userdata)
{
    struct app *a = userdata;
    struct pw_buffer *b = NULL;
    struct spa_buffer *buf = NULL;
    float *dst = NULL;
    const int stride = (int)sizeof(float) * 2;
    int n = 0;

    b = pw_stream_dequeue_buffer(a->stream);
    if (b == NULL) return;

    buf = b->buffer;
    dst = buf->datas[0].data;
    if (dst == NULL) { pw_stream_queue_buffer(a->stream, b); return; }

    n = buf->datas[0].maxsize / stride;
    if (b->requested != 0 && (int)b->requested < n) n = (int)b->requested;
    if (n > MAXF) n = MAXF;
    if (n <= 0) { pw_stream_queue_buffer(a->stream, b); return; }

    unsigned long total = atomic_load_explicit(&a->keys.keystrokes,
                                               memory_order_relaxed);
    int delta = (int)(total - a->consumed);
    a->consumed = total;

    double now = tp_now();
    tp_engine_process(&a->eng, a->tmpl, a->tmpr, n, now, delta,
                      &a->keys.rb, a->quiet ? NULL : &a->sh);

    for (int i = 0; i < n; i++) {
        dst[2 * i]     = a->tmpl[i];
        dst[2 * i + 1] = a->tmpr[i];
    }

    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->stride = stride;
    buf->datas[0].chunk->size   = n * stride;
    pw_stream_queue_buffer(a->stream, b);
}

static void on_param_changed(void *userdata, uint32_t id, const struct spa_pod *param)
{
    struct app *a = userdata;
    struct spa_audio_info_raw info = { 0 };

    if (param == NULL || id != SPA_PARAM_Format) return;
    if (spa_format_audio_raw_parse(param, &info) < 0) return;

    /* F32 交错流。PipeWire 的 adapter 通常会转；若拿到不认识的就打一行警告，不静默出噪音
     */
    if (info.format != SPA_AUDIO_FORMAT_F32)
        fprintf(stderr, "typepad: 警告 —— 协商到的格式不是 F32（%u），可能发出杂音\n",
                (unsigned)info.format);

    int sr = (int)info.rate;
    if (sr > 8000 && sr != a->sr) {
        tp_synth_free(&a->synth);
        tp_synth_init(&a->synth, sr);
        a->sr = sr;
        fprintf(stderr, "typepad: 采样率 %d Hz，%u 声道\n", sr, info.channels);
    }
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .process       = on_process,
    .param_changed = on_param_changed,
};

/* ------------------------------------------------------------------ */
/* TUI                                                                 */
/* ------------------------------------------------------------------ */
static const char *NN[12] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};

static void note_name(int m, char *out, size_t sz)
{
    int pc = ((m % 12) + 12) % 12;
    int oct = m / 12 - 1;
    snprintf(out, sz, "%s%d", NN[pc], oct);
}

static void fmt_dur(double s, char *out, size_t sz)
{
    int m = (int)(s / 60.0);
    int sec = (int)(s - m * 60.0);
    if (m >= 60) snprintf(out, sz, "%d:%02d:%02d", m / 60, m % 60, sec);
    else         snprintf(out, sz, "%02d:%02d", m, sec);
}

static void draw(struct app *a)
{
    float E     = atomic_load_explicit(&a->sh.energy, memory_order_relaxed);
    int   st    = atomic_load_explicit(&a->sh.state,  memory_order_relaxed);
    float br    = atomic_load_explicit(&a->sh.breath_eff, memory_order_relaxed);
    float fa    = atomic_load_explicit(&a->sh.fade_eff,   memory_order_relaxed);
    float bell  = atomic_load_explicit(&a->sh.bell_level, memory_order_relaxed);
    double strk = atomic_load_explicit(&a->sh.streak,  memory_order_relaxed);
    double lng  = atomic_load_explicit(&a->sh.longest, memory_order_relaxed);
    unsigned long ks = atomic_load_explicit(&a->sh.keystrokes, memory_order_relaxed);

    static const char *dot[4] = { "○", "●", "◐", "◑" };
    const char *sdot = (st == TP_PLAYING) ? dot[1] :
                       (st == TP_BREATHING) ? dot[2] : dot[0];

    int cells = (int)(E * 20.0f + 0.5f);
    if (cells < 0) cells = 0;
    if (cells > 20) cells = 20;
    char bar[128] = "";
    /* strcat 属于低效率操作，但我不想使用 Unicode 编码，不然久了就会忘记代码表示什么
     * 其实可以 cahr* ptr=bar; for i in range 20: *ptr = 'UNICODE1', *(ptr + 1) = 'UNICODE2',...
     * 但这样会看不到 ░ 这类字符，索性低效率算了
     */
    for (int i = 0; i < 20; i++) strcat(bar, (i < cells) ? "█" : "░");

    int stars = (int)(bell * 5.0f + 0.5f);
    char sb[32] = "";
    for (int i = 0; i < 5; i++) strcat(sb, (i < stars) ? "●" : "○");

    char n0[8], n1[8], n2[8], n3[8];
    note_name(atomic_load_explicit(&a->sh.pad0, memory_order_relaxed), n0, sizeof n0);
    note_name(atomic_load_explicit(&a->sh.pad1, memory_order_relaxed), n1, sizeof n1);
    note_name(atomic_load_explicit(&a->sh.pad2, memory_order_relaxed), n2, sizeof n2);
    note_name(atomic_load_explicit(&a->sh.pad3, memory_order_relaxed), n3, sizeof n3);

    char ds[32], dl[32], de[32];
    fmt_dur(strk, ds, sizeof ds);
    fmt_dur(lng, dl, sizeof dl);
    fmt_dur(tp_now() - a->start, de, sizeof de);

    printf("\033[H\033[?25l\033[J");
    printf(" \033[1mtypepad\033[0m ── 打字即演奏\n");
    printf(" ──────────────────────────────────────────────────\n");
    printf(" 能量   %s  %.2f\n", bar, E);
    printf(" 状态   %s %s\n", sdot, tp_state_name(st));
    printf(" 和声   %-10s %s %s %s %s\n",
           tp_engine_chord_name(&a->eng), n0, n1, n2, n3);
    printf(" 星光   %s\n", sb);
    printf(" 呼吸   %.1fs / %.1fs  （自适应）\n", br, fa);
    printf(" ──────────────────────────────────────────────────\n");
    printf(" 击键 %-6lu  连续 %s  最长 %s  用时 %s\n", ks, ds, dl, de);
    printf(" ──────────────────────────────────────────────────\n");
    printf(" Ctrl+c 退出程序\n");
    fflush(stdout);
}

static void *tui_thread(void *arg)
{
    struct app *a = arg;
    while (!g_quit) {
        if (!a->quiet) draw(a);
        usleep(100000);
    }
    if (g_ml) pw_main_loop_quit(g_ml);
    return NULL;
}

/* ------------------------------------------------------------------ */
static const char *DEFAULT_CONFIG =
"# typepad — 打字即演奏\n"
"\n"
"bpm          = 68        # 氛围类不需要变速，固定即可\n"
"key          = \"D\"       # 调性中心：C C# D D# E F F# G G# A A# B\n"
"mode         = \"major\"   # major | minor\n"
"\n"
"# ---- 能量：程序手感的来源 ----\n"
"attack_time  = 0.08      # 能量上升时间常数（秒）\n"
"release_time = 12.0      # 停手后能量线性衰减到 0 的时间（秒）\n"
"key_gain     = 0.07      # 每次击键注入的能量（约 15 键饱和）\n"
"\n"
"# ---- 呼吸档：停下来思考时，音乐退到背景但不断 ----\n"
"breath_after = 2.0       # 停顿多久进入呼吸档（秒）\n"
"fade_after   = 15.0      # 再停顿多久开始真正渐弱（秒）\n"
"fade_out_time = 6.0      # 渐弱时长（秒）\n"
"adaptive     = true      # 按打字节奏自动学习上面两个阈值\n"
"\n"
"# ---- 织体：能量决定音乐有多\"厚\" ----\n"
"pad_layer    = 0.15      # E 高于此值出现 pad\n"
"bass_layer   = 0.30      # 出现低音\n"
"bell_layer   = 0.70      # 出现 FM 星光\n"
"chord_min    = 8.0       # 和弦最短持续（秒）：打得越密，和声走得越快\n"
"chord_max    = 14.0\n"
"\n"
"# ---- 输出 ----\n"
"volume       = 0.70\n"
"reverb_wet   = 0.55      # 能量越低，混响越湿\n"
"delay_wet    = 0.28\n"
"bell_density = 2.0       # 满能量时每秒星光音数量\n";

static void cfg_path(char *out, size_t sz)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg) snprintf(out, sz, "%s/typepad/config.toml", xdg);
    else if (home)   snprintf(out, sz, "%s/.config/typepad/config.toml", home);
    else             snprintf(out, sz, "./config.toml");
}

static int mkdir_p(const char *path)
{
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s", path);
    size_t len = strlen(tmp);
    if (len == 0) return -1;
    if (tmp[len - 1] == '/') tmp[len - 1] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    return mkdir(tmp, 0755);
}

static int write_default_config(const char *path)
{
    char dir[600];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; mkdir_p(dir); }

    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs(DEFAULT_CONFIG, f);
    fclose(f);
    return 0;
}

static void usage(const char *prog)
{
    printf(
    "typepad — 打字即演奏（Arch / Wayland / PipeWire）\n"
    "\n"
    "用法: %s [选项]\n"
    "  -c, --config PATH   指定配置文件\n"
    "      --init-config   写入默认配置到 ~/.config/typepad/config.toml\n"
    "  -l, --list-devices  列出检测到的输入设备\n"
    "  -q, --quiet         不显示 TUI\n"
    "  -h, --help\n"
    "\n"
    "首次使用需要读键盘设备：\n"
    "  sudo usermod -aG input $USER   然后重新登录\n"
    "\n"
    "Esc 不会退出（Esc 不算击键）。Ctrl+C 退出。\n", prog);
}

/* ------------------------------------------------------------------ */
int main(int argc, char **argv)
{
    const char *cfgfile = NULL;
    int quiet = 0, list = 0, initcfg = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) {
            if (i + 1 < argc) cfgfile = argv[++i];
        } else if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quiet")) {
            quiet = 1;
        } else if (!strcmp(argv[i], "-l") || !strcmp(argv[i], "--list-devices")) {
            list = 1;
        } else if (!strcmp(argv[i], "--init-config")) {
            initcfg = 1;
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(argv[0]); return 0;
        } else {
            fprintf(stderr, "未知参数: %s\n", argv[i]);
            usage(argv[0]); return 1;
        }
    }

    char cpath[512];
    if (cfgfile) snprintf(cpath, sizeof cpath, "%s", cfgfile);
    else         cfg_path(cpath, sizeof cpath);

    if (initcfg) {
        if (write_default_config(cpath) == 0) {
            printf("已写入 %s\n", cpath);
            return 0;
        }
        fprintf(stderr, "写入失败: %s\n", cpath);
        return 1;
    }

    if (list) return tp_keys_list_devices();

    tp_config cfg;
    tp_config_defaults(&cfg);
    if (tp_config_load(&cfg, cpath) != 0) {
        fprintf(stderr, "typepad: 未找到 %s，使用默认配置。"
                        "（%s --init-config 可生成一份）\n", cpath, argv[0]);
    }

    struct app a;
    memset(&a, 0, sizeof a);
    a.sr = 48000;
    a.quiet = quiet;
    a.start = tp_now();

    tp_synth_init(&a.synth, a.sr);
    tp_engine_init(&a.eng, &a.synth, &cfg);

    if (tp_keys_start(&a.keys) != 0) {
        fprintf(stderr, "typepad: 无法启动键盘监听线程\n");
        return 1;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    pthread_t tui;
    pthread_create(&tui, NULL, tui_thread, &a);

    pw_init(&argc, &argv);
    g_ml = pw_main_loop_new(NULL);
    struct pw_loop *loop = pw_main_loop_get_loop(g_ml);

    a.stream = pw_stream_new_simple(loop, "typepad",
        pw_properties_new(
            PW_KEY_MEDIA_TYPE,    "Audio",
            PW_KEY_MEDIA_CATEGORY, "Playback",
            PW_KEY_MEDIA_ROLE,    "Music",
            NULL),
        &stream_events, &a);

    uint8_t buf[1024];
    struct spa_pod_builder bld = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    const struct spa_pod *params[1];
    params[0] = spa_format_audio_raw_build(&bld, SPA_PARAM_EnumFormat,
        &SPA_AUDIO_INFO_RAW_INIT(
            .format   = SPA_AUDIO_FORMAT_F32,
            .channels = 2,
            .rate     = 48000));

    pw_stream_connect(a.stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
        PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS |
        PW_STREAM_FLAG_RT_PROCESS,
        params, 1);

    if (!quiet)
        fprintf(stderr, "typepad: 运行中。开始打字吧 —— 音乐会在 80ms 内涌起。\n");

    pw_main_loop_run(g_ml);

    /* ---- 收尾 ---- */
    g_quit = 1;
    pthread_join(tui, NULL);
    if (!quiet) printf("\033[2J\033[H\033[?25h");

    tp_keys_stop(&a.keys);
    pw_stream_destroy(a.stream);
    pw_main_loop_destroy(g_ml);
    pw_deinit();
    tp_synth_free(&a.synth);

    char ds[32], dl[32];
    fmt_dur(atomic_load_explicit(&a.sh.longest, memory_order_relaxed), dl, sizeof dl);
    fmt_dur(tp_now() - a.start, ds, sizeof ds);
    printf("typepad 已退出。\n");
    printf("  击键 %lu 次   用时 %s   最长连续码字 %s\n",
           atomic_load_explicit(&a.sh.keystrokes, memory_order_relaxed), ds, dl);
    return 0;
}
