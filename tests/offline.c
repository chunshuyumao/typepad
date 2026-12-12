/* tests/offline.c — 不依赖 PipeWire / evdev 的离线自检
 *
 * 模拟一段真实写作节奏：
 *   0-25s  连续打字（约 5 键/秒）
 *   25-35s 停下思考（呼吸档）
 *   35-90s 彻底离开（渐弱 -> 静默）
 *   90-110s 回来继续写
 * 检查：输出有限、无 NaN、峰值不削爆、包络符合预期形状。
 */
#include "tp.h"
#include "synth.h"
#include "engine.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

#define SR   48000
#define BLK  1024

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { \
    printf("  FAIL: %s\n", msg); fails++; } } while (0)

int main(void)
{
    tp_config cfg;
    tp_config_defaults(&cfg);
    if (tp_config_load(&cfg, "config.toml") != 0)
        printf("（未读到 config.toml，用默认配置）\n");

    tp_synth synth;
    tp_engine eng;
    tp_synth_init(&synth, SR);
    tp_engine_init(&eng, &synth, &cfg);

    /* 打字时间表：秒 -> 该秒内击键次数 */
    static int keys[110];
    for (int s = 0; s < 25; s++)  keys[s] = 5;   /* 稳定码字     */
    for (int s = 25; s < 35; s++) keys[s] = 0;   /* 思考：呼吸档 */
    for (int s = 35; s < 90; s++) keys[s] = 0;   /* 离开：渐弱   */
    for (int s = 90; s < 110; s++) keys[s] = 6;  /* 回来了       */

    float L[BLK], R[BLK];
    double t = 0.0;
    double rms[110];
    double peak_all = 0.0;
    int    nan = 0;
    double e_at[110];
    int    st_at[110];

    double start = 1e18;
    for (int sec = 0; sec < 110; sec++) {
        double acc = 0.0;
        long   cnt = 0;
        int    left = keys[sec];
        for (int blk = 0; blk < SR / BLK; blk++) {
            /* 把这一秒的按键均匀撒进块里 */
            int give = 0;
            if (left > 0 && (blk * BLK) >= (int)((double)(5 - left) / keys[sec] * SR)) {
                give = 1; left--;
            }
            tp_engine_process(&eng, L, R, BLK, t, give, NULL, NULL);
            for (int i = 0; i < BLK; i++) {
                if (!isfinite(L[i]) || !isfinite(R[i])) nan++;
                double x = 0.5 * (L[i] + R[i]);
                acc += x * x;
                if (fabs(x) > peak_all) peak_all = fabs(x);
                cnt++;
            }
            t += (double)BLK / SR;
        }
        rms[sec]  = sqrt(acc / cnt);
        e_at[sec] = eng.e;
        st_at[sec]= eng.state;
        if (start > 1e17 && rms[sec] > 0.001) start = sec;
    }

    /* ---------- 报告 ---------- */
    printf("\n  秒   状态        E      RMS\n");
    for (int s = 0; s < 110; s++) {
        if (s % 5 != 0 && s != 24 && s != 34 && s != 89) continue;
        printf("  %3d  %-10s  %.2f   %.4f\n",
               s, tp_state_name(st_at[s]), e_at[s], rms[s]);
    }

    printf("\n检查项：\n");
    CHECK(nan == 0, "输出出现 NaN / Inf");
    printf("  %s NaN/Inf 样本数 = %d\n", nan ? "FAIL" : "ok  ", nan);

    CHECK(peak_all < 1.001, "峰值超过 1.0（削波）");
    printf("  %s 峰值 = %.3f\n", peak_all < 1.001 ? "ok  " : "FAIL", peak_all);

    CHECK(rms[20] > 0.02, "稳定打字时几乎没声音");
    printf("  %s 打字中 RMS(20s) = %.4f\n", rms[20] > 0.02 ? "ok  " : "FAIL", rms[20]);

    CHECK(rms[30] > rms[20] * 0.25, "呼吸档断得太狠（应该几乎听不出来）");
    printf("  %s 呼吸档 RMS(30s) = %.4f  (%.0f%% of 峰值段)\n",
           rms[30] > rms[20] * 0.25 ? "ok  " : "FAIL", rms[30],
           100.0 * rms[30] / rms[20]);

    CHECK(e_at[30] > 0.65, "停手 5 秒后能量掉太快（呼吸档应几乎不掉）");
    printf("  %s 停手 5s 后 E = %.2f\n", e_at[30] > 0.65 ? "ok  " : "FAIL", e_at[30]);

    CHECK(rms[88] < rms[20] * 0.1, "停手 53 秒后还没静下来");
    printf("  %s 离场 RMS(88s) = %.5f\n", rms[88] < rms[20] * 0.1 ? "ok  " : "FAIL", rms[88]);

    CHECK(st_at[88] == TP_SILENT, "离场后没有进入 SILENT");
    printf("  %s 88s 状态 = %s\n", st_at[88] == TP_SILENT ? "ok  " : "FAIL",
           tp_state_name(st_at[88]));

    CHECK(rms[105] > rms[20] * 0.5, "回来后音乐没有恢复");
    printf("  %s 回归 RMS(105s) = %.4f\n", rms[105] > rms[20] * 0.5 ? "ok  " : "FAIL",
           rms[105]);

    CHECK(e_at[92] > 0.3, "回归后能量上升太慢（attack 应该 <1s）");
    printf("  %s 回归 2s 后 E = %.2f\n", e_at[92] > 0.3 ? "ok  " : "FAIL", e_at[92]);

    /* ---------- 自适应阈值 ---------- */
    printf("\n自适应阈值学习（模拟一位思考停顿 3~25 秒的写作者）：\n");
    {
        tp_synth s2; tp_engine e2;
        tp_synth_init(&s2, SR);
        tp_engine_init(&e2, &s2, &cfg);
        tp_rb rb; tp_rb_reset(&rb);
        static const double pauses[20] = {3,5,4,8,6,12,7,4,15,9,
                                          5,20,6,11,8,4,25,7,10,6};
        double t2 = 0.0;
        for (int i = 0; i < 20; i++) {
            for (int b = 0; b < 300; b++) {                    /* 打字 3 秒 */
                tp_engine_process(&e2, L, R, 480, t2, 1, &rb, NULL);
                t2 += 0.01;
            }
            for (int b = 0; b < (int)(pauses[i] * 100); b++) {  /* 停顿 */
                tp_engine_process(&e2, L, R, 480, t2, 0, &rb, NULL);
                t2 += 0.01;
            }
            tp_rb_push(&rb, (float)pauses[i]);
            tp_engine_process(&e2, L, R, 480, t2, 1, &rb, NULL);
            t2 += 0.01;
        }
        printf("  初始值 breath=%.1fs fade=%.1fs\n", cfg.breath_after, cfg.fade_after);
        printf("  学习后 breath=%.1fs fade=%.1fs\n", e2.breath_eff, e2.fade_eff);
        CHECK(e2.breath_eff > 2.5f, "自适应没能把呼吸阈值拉开（应贴合个人节奏）");
        CHECK(e2.fade_eff > e2.breath_eff * 2.0f, "渐弱阈值没拉开到呼吸的 2 倍以上");
        CHECK(e2.breath_eff <= 15.0f && e2.fade_eff <= 60.0f, "阈值跑出了上限");
        tp_synth_free(&s2);
    }

    printf("\n%s\n", fails ? "=== 有检查未通过 ===" : "=== 全部通过 ===");
    tp_synth_free(&synth);
    return fails ? 1 : 0;
}
