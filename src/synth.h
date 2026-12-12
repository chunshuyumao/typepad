/* synth.h — 氛围类合成器：3-saw pad / FM 星光 / Freeverb / 长延迟 */
#ifndef SYNTH_H
#define SYNTH_H

#define TP_VOICES 32

typedef enum { TP_L_DRONE = 0, TP_L_PAD, TP_L_BASS, TP_L_BELL, TP_NLAYER } tp_layer;

typedef struct {
    int   active;
    int   layer;
    int   note;
    float freq;
    float ph[3];            /* 三个锯齿振荡器相位 */
    float sub_ph;           /* 低八度正弦 */
    float car_ph, mod_ph;   /* FM 星光 */
    float detune[3];        /* 音分 */
    float lfo_ph, lfo_rate, lfo_depth;
    float lp, bp;           /* SVF 状态 */
    float env, a, r;
    double t, dur;          /* 已运行时间 / hold 时长 */
    float amp;
} tp_voice;

typedef struct { float *buf; int size, idx; float store; } tp_comb;
typedef struct { float *buf; int size, idx; } tp_allpass;

typedef struct {
    int    sr;
    tp_voice v[TP_VOICES];
    float  lgain[TP_NLAYER];      /* 各层增益（引擎每帧写入） */

    /* Freeverb */
    tp_comb    comb[2][8];
    tp_allpass ap[2][4];
    float damp1, damp2, roomsize, gain;

    /* 长延迟 */
    float *dl; int dl_size, dl_idx; float dl_lp;

    /* 每块计算一次的滤波器系数 */
    float fc_hz, f_main, f_drone;
} tp_synth;

void tp_synth_init(tp_synth *s, int sr);
void tp_synth_free(tp_synth *s);
void tp_synth_note_on(tp_synth *s, int note, int layer, float dur, float amp);
void tp_synth_render(tp_synth *s, float *L, float *R, int n,
                     float cutoff_hz, float wet, float delay_wet, float master);
void tp_synth_layer_release(tp_synth *s, int layer);

#endif
