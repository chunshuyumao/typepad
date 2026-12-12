/* engine.h — 音乐引擎：能量模型 + 状态机 + 和声漂移 */
#ifndef ENGINE_H
#define ENGINE_H
#include "tp.h"
#include "synth.h"

typedef struct {
    tp_config cfg;
    tp_synth *synth;

    /* 能量：e_raw 为线性慢变量，e 为带快速 attack 的输出值 */
    float e_raw, e;

    /* 状态机 */
    int    state;
    double last_key;        /* 最后一次击键 */
    double fade_begin;      /* <0 = 未进入渐弱 */
    float  swell;           /* 回归时的 0.35s 上扬 */

    /* 自适应阈值 */
    float  hist[64];
    int    hist_n, hist_i;
    float  breath_eff, fade_eff;

    /* 和声 */
    int    chord_idx;
    double chord_t, chord_dur;
    int    pad[4];
    int    bass;
    int    drone[2];
    int    bass_tab[4], pad_tab[4][4];
    const char *name[4];
    int    started;

    /* 星光 */
    float  bell_acc;

    /* 统计 */
    unsigned long keystrokes;
    double streak_start, longest;
} tp_engine;

void tp_engine_init(tp_engine *e, tp_synth *s, const tp_config *c);
/* 返回值为当前是否仍在发声（0 = 可以进入静默） */
void tp_engine_process(tp_engine *e, float *L, float *R, int n,
                       double now, int key_delta, tp_rb *rb, tp_shared *sh);
const char *tp_engine_chord_name(tp_engine *e);

#endif
