/* engine.c — 能量模型 / 状态机 / 和声漂移
 *
 *  - 按键只注入能量，不决定音高。字母频率不均的问题因此被彻底绕开
 *  - E 的 attack（~80ms）与 release（~12s）严格不对称，实现"不立刻停止"的击键声
 *  - 和声每 8~14 秒漂移一次，上方声部每次只走到最近的和弦音（voice leading）
 */
#include "engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static const char *NOTE_NAME[12] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
static char namebuf[4][16];

static unsigned int erng = 0x9e3779b9u;
static float rnd01(void)
{
    erng ^= erng << 13; erng ^= erng >> 17; erng ^= erng << 5;
    return (float)(erng >> 8) / 16777216.0f;
}
static int rnd_n(int n) { return (int)(rnd01() * n) % n; }

static inline float clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
static inline float smooth01(float x) { x = clamp01(x); return x * x * (3.0f - 2.0f * x); }

static int cmpf(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}
static float pct(float *a, int n, float p)
{
    if (n <= 0) return 0.0f;
    float idx = p * (n - 1);
    int i = (int)idx;
    float fr = idx - i;
    if (i + 1 >= n) return a[n - 1];
    return a[i] * (1.0f - fr) + a[i + 1] * fr;
}

/* 记录键盘敲击的停顿
 * 不能统计全部击键间隔，因为打字时的间隔只有 0.2 秒，会把阈值推到下限
 */
static void push_pause(tp_engine *e, float iv)
{
    if (iv < 0.5f)  return;      /* 不算停顿 */
    if (iv > 60.0f) return;      /* 时间太长，不是思考 */
    e->hist[e->hist_i] = iv;
    e->hist_i = (e->hist_i + 1) % 64;
    if (e->hist_n < 64) e->hist_n++;
}

/* 自适应：从击键的*思考停顿*分布里学阈值 */
static void recompute_thresholds(tp_engine *e)
{
    if (!e->cfg.adaptive || e->hist_n < 5) return;
    float a[64];
    memcpy(a, e->hist, sizeof(float) * e->hist_n);
    qsort(a, e->hist_n, sizeof(float), cmpf);

    /* 30 分位：大多数思考停顿都该落在呼吸档里，而不是被判成*离开* */
    float b = pct(a, e->hist_n, 0.30f);
    /* 85 分位：只有比绝大多数停顿都久，才真的开始渐弱 */
    float f = pct(a, e->hist_n, 0.85f) * 1.25f;

    if (b < 1.5f)  b = 1.5f;     /* 下限：低于此会把正常思考误判成停顿 */
    if (b > 15.0f) b = 15.0f;
    if (f < b * 2.5f) f = b * 2.5f;
    if (f > 60.0f)  f = 60.0f;

    /* 迟滞：缓慢靠拢，不跳变
     * 但样本很少时（冷启动）用大步长，否则要攒几十次停顿才收敛
     * 步长 1/(n-3) 从 0.50 起衰减，n>=10 后落回原来的 0.15 / 0.10
     * TODO: 可能需要调整
     */
    float step = 1.0f / (float)(e->hist_n - 3);
    if (step > 1.0f) step = 1.0f;
    float ab = step > 0.15f ? step : 0.15f;
    float af = step > 0.10f ? step : 0.10f;
    e->breath_eff += (b - e->breath_eff) * ab;
    e->fade_eff   += (f - e->fade_eff)   * af;
}

static void start_drone(tp_engine *e)
{
    tp_synth_note_on(e->synth, e->drone[0], TP_L_DRONE, 1e9, 0.85f);
    tp_synth_note_on(e->synth, e->drone[1], TP_L_DRONE, 1e9, 0.70f);
}

static void schedule_chord(tp_engine *e, int idx)
{
    e->chord_idx = idx;

    /* voice leading：每个声部只走到新和弦里离它最近的那个音（可跨八度） */
    for (int i = 0; i < 4; i++) {
        int t = e->pad_tab[idx][i];
        int prev = e->pad[i];
        int best = t, bd = 1 << 30;
        for (int k = -2; k <= 2; k++) {
            int cand = t + 12 * k;
            int d = cand - prev;
            if (d < 0) d = -d;
            if (d < bd) { bd = d; best = cand; }
        }
        e->pad[i] = best;
    }

    /* 击键越密，和声推进越快——音乐变忙不变快 */
    float dur = e->cfg.chord_max - (e->cfg.chord_max - e->cfg.chord_min) * e->e;
    dur *= 0.9f + 0.2f * rnd01();
    e->chord_dur = dur;
    e->chord_t   = 0.0;

    for (int i = 0; i < 4; i++)
        tp_synth_note_on(e->synth, e->pad[i], TP_L_PAD, dur * 1.12f, 0.55f);
    tp_synth_note_on(e->synth, e->bass_tab[idx], TP_L_BASS, dur * 1.05f, 0.70f);
}

static void trigger_bell(tp_engine *e)
{
    int n = e->pad[rnd_n(4)] + 12 * (1 + rnd_n(2));
    if (n > 100) n -= 12;
    tp_synth_note_on(e->synth, n, TP_L_BELL, 0.02f, 0.50f);
}

/* ------------------------------------------------------------------ */
void tp_engine_init(tp_engine *e, tp_synth *s, const tp_config *c)
{
    memset(e, 0, sizeof(*e));
    e->cfg    = *c;
    e->synth  = s;
    e->state  = TP_SILENT;
    e->last_key   = tp_now();
    e->fade_begin = -1.0;
    e->breath_eff = c->breath_after;
    e->fade_eff   = c->fade_after;
    e->chord_dur  = c->chord_max;

    static const int maj_bass[4]    = {38, 45, 47, 43};
    static const int maj_pad[4][4]  = {{57,61,66,69},{57,61,64,71},
                                       {59,62,66,69},{55,59,62,67}};
    static const int min_bass[4]    = {45, 41, 48, 43};
    static const int min_pad[4][4]  = {{60,64,67,72},{57,60,64,69},
                                       {59,64,67,71},{55,59,62,67}};
    /* 和弦根音相对主音的半音偏移 */
    static const int maj_off[4]     = {0, 7, 9, 5};
    static const int min_off[4]     = {0, 8, 3, 10};
    static const char *maj_q[4]     = {"maj7", "add9", "m7", "maj7"};
    static const char *min_q[4]     = {"m7", "maj7", "maj7", ""};

    const int base_pc = c->minor ? 9 : 2;
    int shift = c->root - base_pc;
    while (shift >  6) shift -= 12;
    while (shift < -6) shift += 12;

    for (int i = 0; i < 4; i++) {
        e->bass_tab[i] = (c->minor ? min_bass[i] : maj_bass[i]) + shift;
        while (e->bass_tab[i] < 33) e->bass_tab[i] += 12;
        while (e->bass_tab[i] > 50) e->bass_tab[i] -= 12;

        int mean = 0;
        for (int k = 0; k < 4; k++) {
            e->pad_tab[i][k] = (c->minor ? min_pad[i][k] : maj_pad[i][k]) + shift;
            mean += e->pad_tab[i][k];
        }
        mean /= 4;
        while (mean < 58) { for (int k = 0; k < 4; k++) e->pad_tab[i][k] += 12; mean += 12; }
        while (mean > 72) { for (int k = 0; k < 4; k++) e->pad_tab[i][k] -= 12; mean -= 12; }

        int pc = ((c->root + (c->minor ? min_off[i] : maj_off[i])) % 12 + 12) % 12;
        snprintf(namebuf[i], sizeof namebuf[i], "%s%s",
                 NOTE_NAME[pc], c->minor ? min_q[i] : maj_q[i]);
        e->name[i] = namebuf[i];
    }
    memcpy(e->pad, e->pad_tab[0], sizeof e->pad);

    /* Drone：主音 + 五度，长音，滤波压得很暗 */
    int tonic = 48 + (((c->root % 12) + 12) % 12);
    e->drone[0] = tonic;
    e->drone[1] = tonic + 7;
}

/* ------------------------------------------------------------------ */
void tp_engine_process(tp_engine *e, float *L, float *R, int n,
                       double now, int key_delta, tp_rb *rb, tp_shared *sh)
{
    const tp_config *c = &e->cfg;
    float dt = (float)n / (float)e->synth->sr;

    /* 1) 吸收击键间隔 -> 只把*超过当前呼吸阈值、但间隔又缩短*的停顿喂给自适应 */
    float iv;
    int got = 0;
    while (rb && tp_rb_pop(rb, &iv)) {
        if (iv > e->breath_eff) { push_pause(e, iv); got = 1; }
    }
    if (got) recompute_thresholds(e);

    /* 2) 击键 -> 注入能量 + 立刻回到 PLAYING */
    if (key_delta > 0) {
        if (now - e->last_key > e->breath_eff) e->streak_start = now;
        e->last_key = now;
        e->keystrokes += (unsigned long)key_delta;
        if (e->state == TP_SILENT || e->state == TP_FADING) e->swell = 1.0f;
        e->state = TP_PLAYING;
        e->fade_begin = -1.0;
        e->e_raw += c->key_gain * (float)key_delta;
        if (e->e_raw > 1.0f) e->e_raw = 1.0f;
    }

    /* 3) 无击键 -> 状态推进 */
    if (key_delta == 0 && e->state != TP_SILENT) {
        double idle = now - e->last_key;
        if (idle > e->fade_eff) {
            if (e->state != TP_FADING) {
                /* 不从句中掐断，最多再等 2 秒 */
                double remain = e->chord_dur - e->chord_t;
                if (remain < 0.15) remain = 0.15;
                if (remain > 2.0)  remain = 2.0;
                e->fade_begin = now + remain;
            }
            e->state = TP_FADING;
        } else if (idle > e->breath_eff) {
            if (e->state == TP_PLAYING) e->state = TP_BREATHING;
        }
    }

    /* 4) 能量：快 attack（80ms）/ 慢 release（12s）
     *
     * 衰减速率按状态分级：
     *   呼吸档几乎不掉能量，只有真的走了（FADING）才加速沉下去。
     */
    float k = 1.0f;
    if      (e->state == TP_BREATHING) k = 0.35f;
    else if (e->state == TP_FADING)    k = 2.00f;
    e->e_raw -= dt * k / c->release_time;
    if (e->e_raw < 0.0f) e->e_raw = 0.0f;
    if (e->e > e->e_raw) e->e = e->e_raw;                             /* 释放：跟随线性衰减 */
    else                 e->e = fminf(e->e_raw, e->e + dt / c->attack_time);

    /* 5) 渐弱与回归上扬 */
    float fade = 1.0f;
    if (e->fade_begin >= 0.0) {
        if (now > e->fade_begin) {
            fade = 1.0f - (float)((now - e->fade_begin) / c->fade_out_time);
            if (fade <= 0.0f) {
                fade = 0.0f;
                e->state = TP_SILENT;
                e->fade_begin = -1.0;
            }
        }
    }
    if (e->state == TP_SILENT) fade = 0.0f;
    e->swell -= dt / 0.35f;
    if (e->swell < 0.0f) e->swell = 0.0f;

    /* 6) 和声推进与星光 */
    if (e->state != TP_SILENT) {
        if (!e->started) {
            e->started = 1;
            start_drone(e);
            e->chord_t = e->chord_dur;      /* 立刻出第一和弦，不用等 8 秒 */
            schedule_chord(e, 0);
        }
        e->chord_t += dt;
        if (e->chord_t >= e->chord_dur)
            schedule_chord(e, (e->chord_idx + 1) % 4);

        if (e->e > c->bell_layer) {
            float lvl = (e->e - c->bell_layer) / (1.0f - c->bell_layer);
            e->bell_acc += dt * c->bell_density * lvl;
            while (e->bell_acc >= 1.0f) { e->bell_acc -= 1.0f; trigger_bell(e); }
        } else {
            e->bell_acc = 0.0f;
        }
    } else {
      if (e->started) {
        tp_synth_layer_release(e->synth, TP_L_DRONE);
        e->started = 0;
      }
    }

    /* 7) 能量 -> 织体厚度 + 音色亮度 */
    float E = e->e;
    float act = (e->state != TP_SILENT) ? 1.0f : 0.0f;
    float lpad  = smooth01((E - (c->pad_layer  - 0.12f)) / 0.18f);
    float lbass = smooth01((E - (c->bass_layer - 0.12f)) / 0.18f);
    float lbell = smooth01((E -  c->bell_layer)          / 0.20f);

    e->synth->lgain[TP_L_DRONE] = act * fade * 0.30f;
    e->synth->lgain[TP_L_PAD]   = act * fade * lpad  * 0.55f;
    e->synth->lgain[TP_L_BASS]  = act * fade * lbass * 0.50f;
    e->synth->lgain[TP_L_BELL]  = act * fade * lbell * 0.45f;

    float cutoff = 200.0f * powf(2.0f, 4.3f * E);         /* 200Hz -> ~3.9kHz */
    float wet    = c->reverb_wet * (1.0f - 0.5f * E);     /* 能量越低越潮湿 */
    float dwet   = c->delay_wet  * (1.0f - 0.4f * E);
    float master = c->volume * fade * (0.5f + 0.5f * E) * (1.0f + 0.25f * e->swell);

    tp_synth_render(e->synth, L, R, n, cutoff, wet, dwet, master);

    /* 8) 共享状态（给 TUI） */
    if (sh) {
        double streak = (e->state == TP_SILENT) ? 0.0 : (now - e->streak_start);
        if (streak > e->longest) e->longest = streak;
        atomic_store_explicit(&sh->keystrokes, e->keystrokes, memory_order_relaxed);
        atomic_store_explicit(&sh->energy,     E,             memory_order_relaxed);
        atomic_store_explicit(&sh->state,      e->state,      memory_order_relaxed);
        atomic_store_explicit(&sh->breath_eff, e->breath_eff, memory_order_relaxed);
        atomic_store_explicit(&sh->fade_eff,   e->fade_eff,   memory_order_relaxed);
        atomic_store_explicit(&sh->chord,      e->chord_idx,  memory_order_relaxed);
        atomic_store_explicit(&sh->pad0,       e->pad[0],     memory_order_relaxed);
        atomic_store_explicit(&sh->pad1,       e->pad[1],     memory_order_relaxed);
        atomic_store_explicit(&sh->pad2,       e->pad[2],     memory_order_relaxed);
        atomic_store_explicit(&sh->pad3,       e->pad[3],     memory_order_relaxed);
        atomic_store_explicit(&sh->bell_level, lbell,         memory_order_relaxed);
        atomic_store_explicit(&sh->streak,     streak,        memory_order_relaxed);
        atomic_store_explicit(&sh->longest,    e->longest,    memory_order_relaxed);
    }
}

/* 供 TUI 取和弦名 */
const char *tp_engine_chord_name(tp_engine *e)
{
    return e->name[e->chord_idx];
}
