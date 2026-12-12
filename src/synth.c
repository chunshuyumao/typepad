/* synth.c — 氛围类合成器
 *
 * DRONE : 持续低音（根音 + 五度），永不释放
 * PAD   : 3 锯齿 + 低八度 sub，经 SVF，截止频率由能量驱动
 * BASS  : 和弦根音长音
 * BELL  : FM 星光（c:mod = 1:3.5，mod index 衰减）
 */
#include "synth.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define COMB_TUNE_N 8
#define AP_TUNE_N   4
#define STEREO_SPREAD 23

static const int comb_tune[COMB_TUNE_N] = {1116,1188,1277,1356,1422,1491,1557,1617};
static const int ap_tune[AP_TUNE_N]     = {556, 441, 341, 225};

static unsigned int rng_state = 0x12345678u;
static float rnd_uniform(void)          /* 0..1 */
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return (float)(rng_state >> 8) / 16777216.0f;
}
static float rnd_range(float a, float b) { return a + (b - a) * rnd_uniform(); }

static float midi_to_hz(int m) { return 440.0f * powf(2.0f, (m - 69) / 12.0f); }

/* ---------------- 混响单元 ---------------- */
static float comb_proc(tp_comb *c, float in, float fb, float d1, float d2)
{
    float out = c->buf[c->idx];
    c->store = out * d2 + c->store * d1;
    c->buf[c->idx] = in + c->store * fb;
    if (++c->idx >= c->size) c->idx = 0;
    return out;
}

static float ap_proc(tp_allpass *a, float in, float fb)
{
    float bufout = a->buf[a->idx];
    float out = -in + bufout;
    a->buf[a->idx] = in + bufout * fb;
    if (++a->idx >= a->size) a->idx = 0;
    return out;
}

/* ---------------- 生命周期 ---------------- */
void tp_synth_init(tp_synth *s, int sr)
{
    /*为什么不直接使用 sizeof(tp_synth)？因为指针不可信，最好获得原始类型*/
    memset(s, 0, sizeof *s);
    s->sr = sr > 8000 ? sr : 48000;

    float scale = (float)s->sr / 44100.0f;
    for (int ch = 0; ch < 2; ch++) {
        for (int i = 0; i < COMB_TUNE_N; i++) {
            int sz = (int)(comb_tune[i] * scale) + (ch ? STEREO_SPREAD : 0);
            if (sz < 32) sz = 32;
            s->comb[ch][i].buf = calloc(sz, sizeof(float));
            s->comb[ch][i].size = sz;
        }
        for (int i = 0; i < AP_TUNE_N; i++) {
            int sz = (int)(ap_tune[i] * scale);
            if (sz < 32) sz = 32;
            s->ap[ch][i].buf = calloc(sz, sizeof(float));
            s->ap[ch][i].size = sz;
        }
    }

    /* 长尾 + 中等阻尼，营造"沉入水中"的暗色尾巴 */
    s->roomsize = 0.82f;                       /* -> feedback = 0.82*0.28+0.7 */
    s->damp1    = 0.55f;
    s->damp2    = 1.0f - s->damp1;
    s->gain     = 0.015f;                      /* freeverb fixedgain */

    s->dl_size = (int)(1.6f * s->sr);
    s->dl = calloc(s->dl_size, sizeof(float));
    s->dl_idx = 0;
    s->dl_lp = 0.0f;

    for (int i = 0; i < TP_NLAYER; i++) s->lgain[i] = 0.0f;
    s->fc_hz = 400.0f;
    s->f_main = 0.05f;
    s->f_drone = 0.02f;
}

void tp_synth_free(tp_synth *s)
{
    for (int ch = 0; ch < 2; ch++) {
        for (int i = 0; i < COMB_TUNE_N; i++) free(s->comb[ch][i].buf);
        for (int i = 0; i < AP_TUNE_N; i++)   free(s->ap[ch][i].buf);
    }
    free(s->dl);
    memset(s, 0, sizeof *s);
}

/* ---------------- 发声 ---------------- */
void tp_synth_note_on(tp_synth *s, int note, int layer, float dur, float amp)
{
    tp_voice *v = NULL;
    for (int i = 0; i < TP_VOICES; i++)
        if (!s->v[i].active) { v = &s->v[i]; break; }

    if (!v) {   /* 抢占：最老的、非 drone 的 voice */
        tp_voice *old = NULL;
        for (int i = 0; i < TP_VOICES; i++) {
            if (s->v[i].layer == TP_L_DRONE) continue;
            if (!old || s->v[i].t > old->t) old = &s->v[i];
        }
        v = old ? old : &s->v[0];
    }

    memset(v, 0, sizeof *v);
    v->active = 1;
    v->layer  = layer;
    v->note   = note;
    v->freq   = midi_to_hz(note);
    v->dur    = dur;
    v->amp    = amp;
    v->t      = 0.0;
    v->env    = 0.0f;
    v->lfo_rate  = rnd_range(0.05f, 0.22f);
    v->lfo_depth = rnd_range(0.15f, 0.30f);
    v->lfo_ph    = rnd_uniform();

    for (int k = 0; k < 3; k++) {
        v->detune[k] = rnd_range(-8.0f, 8.0f);
        v->ph[k]     = rnd_uniform();
    }
    v->sub_ph = rnd_uniform();
    v->mod_ph = rnd_uniform();
    v->car_ph = 0.0f;

    switch (layer) {
    case TP_L_DRONE: v->a = 2.5f; v->r = 3.0f; break;
    case TP_L_PAD:   v->a = 1.20f; v->r = 2.20f; break;
    case TP_L_BASS:  v->a = 0.90f; v->r = 1.60f; break;
    case TP_L_BELL:  v->a = 0.004f; v->r = 2.60f; break;
    default:         v->a = 0.50f; v->r = 1.00f; break;
    }
}

/* ---------------- 渲染 ---------------- */
static inline float softclip(float x)
{
    const float th = 0.70f;
    if (x > th)       return th + (1.0f - th) * tanhf((x - th) / (1.0f - th));
    else if (x < -th) return -th - (1.0f - th) * tanhf((-x - th) / (1.0f - th));
    return x;
}

void tp_synth_render(tp_synth *s, float *L, float *R, int n,
                     float cutoff_hz, float wet, float delay_wet, float master)
{
    const float dt = 1.0f / (float)s->sr;
    const float QRECIP = 1.4142136f;      /* Q = 0.707 */

    s->fc_hz = cutoff_hz;
    if (s->fc_hz < 40.0f)  s->fc_hz = 40.0f;
    if (s->fc_hz > 7000.0f) s->fc_hz = 7000.0f;

    float f  = 2.0f * sinf(M_PI * s->fc_hz / (float)s->sr);
    float fd = 2.0f * sinf(M_PI * (s->fc_hz * 0.35f) / (float)s->sr);
    if (f  > 1.0f) f  = 1.0f;
    if (fd > 1.0f) fd = 1.0f;
    s->f_main  = f;
    s->f_drone = fd;

    const float fb  = 0.7f + 0.28f * s->roomsize;
    const float d1  = s->damp1, d2 = s->damp2;
    const float dry = 1.0f - 0.35f * wet;

    for (int i = 0; i < n; i++) {
        float mono = 0.0f;

        for (int vi = 0; vi < TP_VOICES; vi++) {
            tp_voice *v = &s->v[vi];
            if (!v->active) continue;

            /* --- LFO --- */
            v->lfo_ph += v->lfo_rate * dt;
            if (v->lfo_ph >= 1.0f) v->lfo_ph -= 1.0f;
            float lfo = sinf(2.0f * M_PI * v->lfo_ph) * v->lfo_depth;

            /* --- 包络 --- */
            v->t += dt;
            if (v->t < v->a) {
                float x = (float)(v->t / v->a);
                v->env = x * x * (3.0f - 2.0f * x);
            } else if (v->t < v->a + v->dur) {
                v->env = 1.0f;
            } else {
                float u = (float)((v->t - v->a - v->dur) / v->r);
                if (u >= 1.0f) { v->active = 0; continue; }
                v->env = 1.0f - u;
            }

            float out;
            if (v->layer == TP_L_BELL) {
                /* FM 星光：ratio 3.5，调制指数快速衰减 */
                v->mod_ph += v->freq * 3.5f * dt;
                v->car_ph += v->freq * dt;
                if (v->mod_ph >= 1.0f) v->mod_ph -= 1.0f;
                if (v->car_ph >= 1.0f) v->car_ph -= 1.0f;
                float idx = 4.0f * expf(-(float)v->t / 0.28f);
                out = sinf(2.0f * M_PI * v->car_ph +
                           idx * sinf(2.0f * M_PI * v->mod_ph));
            } else {
                float saw = 0.0f;
                for (int k = 0; k < 3; k++) {
                    /* 2^(cents/1200) 的小角近似，|cents|<12 时误差 < 0.1% */
                    float ratio = 1.0f + (v->detune[k] + lfo * 3.0f) * 5.776e-4f;
                    v->ph[k] += v->freq * ratio * dt;
                    if (v->ph[k] >= 1.0f) v->ph[k] -= 1.0f;
                    if (v->ph[k] < 0.0f)  v->ph[k] += 1.0f;
                    saw += 2.0f * v->ph[k] - 1.0f;
                }
                saw *= (1.0f / 3.0f);
                v->sub_ph += v->freq * 0.5f * dt;
                if (v->sub_ph >= 1.0f) v->sub_ph -= 1.0f;
                float sig = saw + 0.45f * sinf(2.0f * M_PI * v->sub_ph);

                float ff = (v->layer == TP_L_DRONE) ? s->f_drone : s->f_main;
                float hp = sig - v->lp - QRECIP * v->bp;
                v->bp += ff * hp;
                v->lp += ff * v->bp;
                out = v->lp;
            }

            float g = v->amp * (1.0f + lfo * 0.30f) * s->lgain[v->layer];
            mono += out * v->env * g;
        }

        mono *= 0.22f;

        /* --- 长延迟（反馈环内低通，越反馈越暗） --- */
        float dlout = s->dl[s->dl_idx];
        s->dl[s->dl_idx] = mono + s->dl_lp;
        s->dl_lp += 0.40f * (dlout * 0.36f - s->dl_lp);
        int tapr = s->dl_idx - (int)(0.037f * s->sr);
        if (tapr < 0) tapr += s->dl_size;
        float dlout_r = s->dl[tapr];
        if (++s->dl_idx >= s->dl_size) s->dl_idx = 0;

        /* --- Freeverb --- */
        float g_in = mono * s->gain;
        float rl = 0.0f, rr = 0.0f;
        for (int k = 0; k < COMB_TUNE_N; k++) {
            rl += comb_proc(&s->comb[0][k], g_in, fb, d1, d2);
            rr += comb_proc(&s->comb[1][k], g_in, fb, d1, d2);
        }
        for (int k = 0; k < AP_TUNE_N; k++) {
            rl = ap_proc(&s->ap[0][k], rl, 0.5f);
            rr = ap_proc(&s->ap[1][k], rr, 0.5f);
        }

        float ol = mono * dry + rl * wet * 6.0f + dlout   * delay_wet;
        float orr = mono * dry + rr * wet * 6.0f + dlout_r * delay_wet;
        L[i] = softclip(ol * master);
        R[i] = softclip(orr * master);
    }
}

void tp_synth_layer_release(tp_synth *s, int layer)
{
    for (int i = 0; i < TP_VOICES; i++)
        if (s->v[i].active && s->v[i].layer == layer)
            s->v[i].dur = 0.0;      /* 让它落进 release（drone 的 r = 3.0s） */
}
