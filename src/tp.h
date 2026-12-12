/* tp.h — typepad 公共类型与工具
 *
 * typepad: 打字即演奏。按键不产生音符，只产生"能量"。
 *         音乐由引擎在和声网格上生成。
 */
#ifndef TP_H
#define TP_H

#include <stdatomic.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* 时钟                                                                */
/* ------------------------------------------------------------------ */
static inline double tp_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* ------------------------------------------------------------------ */
/* 状态机                                                              */
/* ------------------------------------------------------------------ */
enum {
    TP_SILENT    = 0,   /* 静默：只剩混响尾 */
    TP_PLAYING   = 1,   /* 完整织体 */
    TP_BREATHING = 2,   /* 呼吸档：思考时音乐退到背景但不断 */
    TP_FADING    = 3    /* 渐弱：乐句结束后沉入水中 */
};

static inline const char *tp_state_name(int s)
{
    switch (s) {
    case TP_PLAYING:   return "PLAYING";
    case TP_BREATHING: return "BREATHING";
    case TP_FADING:    return "FADING";
    default:           return "SILENT";
    }
}

/* ------------------------------------------------------------------ */
/* 配置                                                                */
/* ------------------------------------------------------------------ */
typedef struct {
    float bpm;
    int   root;             /* 0=C 1=C# ... 11=B（音级） */
    int   minor;            /* 0 大调 / 1 小调 */

    float attack_time;      /* 能量上升时间常数（秒） */
    float release_time;     /* 停手后能量线性衰减到 0 的时间（秒） */
    float key_gain;         /* 每次击键注入的能量 */

    float breath_after;     /* 停顿多久进入呼吸档（秒） */
    float fade_after;       /* 再停顿多久开始渐弱（秒） */
    float fade_out_time;    /* 渐弱时长（秒） */
    int   adaptive;         /* 按打字节奏自动调整上面两个阈值 */

    float pad_layer;        /* E 高于此值出现 pad */
    float bass_layer;
    float bell_layer;
    float chord_min;        /* 和弦最短持续（秒） */
    float chord_max;

    float volume;
    float reverb_wet;
    float delay_wet;
    float bell_density;     /* 满能量时每秒星光音数量 */
} tp_config;

void tp_config_defaults(tp_config *c);
int  tp_config_load(tp_config *c, const char *path);   /* 0 = 成功 */

/* ------------------------------------------------------------------ */
/* 单生产者 / 单消费者 环形缓冲（击键间隔，用于自适应）                */
/* ------------------------------------------------------------------ */
#define TP_RB_SIZE 64

typedef struct {
    float       v[TP_RB_SIZE];
    _Atomic int head;
    int         tail;       /* 仅消费者写 */
} tp_rb;

static inline void tp_rb_reset(tp_rb *r)
{
    atomic_store_explicit(&r->head, 0, memory_order_relaxed);
    r->tail = 0;
}

static inline void tp_rb_push(tp_rb *r, float x)
{
    int h = atomic_load_explicit(&r->head, memory_order_relaxed);
    r->v[h % TP_RB_SIZE] = x;
    atomic_store_explicit(&r->head, h + 1, memory_order_release);
}

static inline int tp_rb_pop(tp_rb *r, float *out)
{
    int h = atomic_load_explicit(&r->head, memory_order_acquire);
    if (h - r->tail > TP_RB_SIZE) r->tail = h - TP_RB_SIZE;  /* 落后太多则丢弃旧值 */
    if (r->tail >= h) return 0;
    *out = r->v[r->tail % TP_RB_SIZE];
    r->tail++;
    return 1;
}

/* ------------------------------------------------------------------ */
/* 引擎 -> TUI 的共享状态（原子量，只做展示，允许轻微竞态）            */
/* ------------------------------------------------------------------ */
typedef struct {
    _Atomic unsigned long keystrokes;
    _Atomic float         energy;
    _Atomic int           state;
    _Atomic float         breath_eff;
    _Atomic float         fade_eff;
    _Atomic int           chord;      /* 0..3 */
    _Atomic int           pad0, pad1, pad2, pad3;
    _Atomic float         bell_level; /* 0..1 */
    _Atomic double        streak;     /* 当前连续码字时长 */
    _Atomic double        longest;    /* 最长连续码字时长 */
} tp_shared;

#endif /* TP_H */
