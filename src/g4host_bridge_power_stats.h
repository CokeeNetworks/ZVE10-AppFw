#ifndef G4HOST_BRIDGE_POWER_STATS_H
#define G4HOST_BRIDGE_POWER_STATS_H

/* 极轻量电池采样/耗电统计（RAM-only，不写闪存）。
 * 依赖现有 g4batt_upm_pct 缓存；每 30s 或百分比变化时记录一条。
 * 估算仅在已有足够放电样本时给出，否则明确显示采样中。 */

#include <stdint.h>
#include <stddef.h>
#include "g4host_bridge_batt.h"

#define G4PWR_STATS_CAP 64u
#define G4PWR_STATS_SAMPLE_MS 30000ULL

typedef struct {
    uint32_t sec;
    int16_t  pct;
    uint8_t  valid;
} g4pwr_sample_t;

static g4pwr_sample_t g_g4pwr_samples[G4PWR_STATS_CAP];
static uint32_t g_g4pwr_count = 0u;
static uint32_t g_g4pwr_head = 0u; /* next write index */
static uint32_t g_g4pwr_last_sample_sec = 0u;
static int32_t  g_g4pwr_last_pct = -1;
static uint64_t g_g4pwr_last_poll_ms = 0ULL;

static inline void g4pwr_stats_reset(void)
{
    g_g4pwr_count = 0u;
    g_g4pwr_head = 0u;
    g_g4pwr_last_sample_sec = 0u;
    g_g4pwr_last_pct = -1;
    g_g4pwr_last_poll_ms = 0ULL;
}

/* 可在每帧调用；内部先做 1s 节流，不会每帧除毫秒。 */
static inline void g4pwr_stats_tick(uint64_t now_ms)
{
    if (g_g4pwr_last_poll_ms != 0ULL && now_ms >= g_g4pwr_last_poll_ms &&
        (now_ms - g_g4pwr_last_poll_ms) < 1000ULL) {
        return;
    }
    g_g4pwr_last_poll_ms = now_ms;
    int32_t pct = g4batt_get_upm_pct();
    if (pct < 0 || pct > 100) return;
    uint32_t sec = (uint32_t)(now_ms / 1000ULL);
    if (g_g4pwr_count != 0u && pct == g_g4pwr_last_pct &&
        sec >= g_g4pwr_last_sample_sec &&
        (uint64_t)(sec - g_g4pwr_last_sample_sec) * 1000ULL < G4PWR_STATS_SAMPLE_MS) {
        return;
    }
    g4pwr_sample_t *s = &g_g4pwr_samples[g_g4pwr_head];
    s->sec = sec;
    s->pct = (int16_t)pct;
    s->valid = 1u;
    g_g4pwr_head = (g_g4pwr_head + 1u) % G4PWR_STATS_CAP;
    if (g_g4pwr_count < G4PWR_STATS_CAP) g_g4pwr_count++;
    g_g4pwr_last_sample_sec = sec;
    g_g4pwr_last_pct = pct;
}

static inline uint32_t g4pwr_stats_count(void)
{
    return g_g4pwr_count;
}

static inline int32_t g4pwr_stats_current_pct(void)
{
    int32_t pct = g4batt_get_upm_pct();
    return (pct >= 0 && pct <= 100) ? pct : -1;
}

/* 返回 1 表示有有效趋势；rate_x10 单位 0.1%/h，remain_min=-1 表示尚不可估算。 */
static inline int g4pwr_stats_summary(int32_t *cur_pct, uint32_t *samples,
                                      uint32_t *span_s, int32_t *rate_x10,
                                      int32_t *remain_min)
{
    if (cur_pct) *cur_pct = g4pwr_stats_current_pct();
    if (samples) *samples = g_g4pwr_count;
    if (span_s) *span_s = 0u;
    if (rate_x10) *rate_x10 = 0;
    if (remain_min) *remain_min = -1;
    if (g_g4pwr_count == 0u) return 0;

    /* 找最旧样本（环形缓冲从 head 回退 count） */
    uint32_t oldest_idx = (g_g4pwr_head + G4PWR_STATS_CAP - g_g4pwr_count) % G4PWR_STATS_CAP;
    const g4pwr_sample_t *oldest = &g_g4pwr_samples[oldest_idx];
    uint32_t newest_idx = (g_g4pwr_head + G4PWR_STATS_CAP - 1u) % G4PWR_STATS_CAP;
    const g4pwr_sample_t *newest = &g_g4pwr_samples[newest_idx];
    uint32_t span = (newest->sec >= oldest->sec) ? (newest->sec - oldest->sec) : 0u;
    if (span_s) *span_s = span;
    if (span < 120u || oldest->pct <= newest->pct) return 0;
    int32_t drop = (int32_t)oldest->pct - (int32_t)newest->pct;
    int32_t rate = (int32_t)(((int64_t)drop * 36000LL) / (int64_t)span); /* 0.1%/h */
    if (rate <= 0) return 0;
    if (rate_x10) *rate_x10 = rate;
    if (remain_min && newest->pct > 0) *remain_min = (int32_t)(((int64_t)newest->pct * 600LL) / (int64_t)rate);
    return 1;
}

#endif /* G4HOST_BRIDGE_POWER_STATS_H */
