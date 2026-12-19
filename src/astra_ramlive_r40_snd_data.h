#ifndef ASTRA_RAMLIVE_R40_SND_DATA_H
#define ASTRA_RAMLIVE_R40_SND_DATA_H
/*
 * astra_ramlive_r40_snd_data.h —— 纯内存核心 WAV -> Sony F0 (format=6) 抗混叠 DSP 转码框架
 *
 * 这段代码证明什么：
 *   1. 彻底剥离原先常驻 .rodata 的 28.5KB 硬编码音频数组，内存仅保留核心 PCM 解码与 F0 块量化框架；
 *   2. 经 Dslr_Emnt_FocusLock.bin 实证：Sony DSP format=6 系统音 32B/块首字节 blk[0] 存储左移阶数 sh ∈ [0..7]
 *      (pcm16 = int8 << sh)；本框架支持任意 8/16/24/32-bit 单/双声道 8kHz..96kHz RIFF WAV 去直流、裁首部静音、
 *      抗混叠积分重采样至 24kHz 并峰值保护编码为原生 F0 块。
 */
#ifdef ZVE10_RAMLIVE
#include <stdint.h>

static inline int32_t rl_r59_pcm_frame(const uint8_t *pcm, uint32_t idx, uint16_t align, uint16_t ch, uint16_t bps)
{
    const uint8_t *p = pcm + (size_t)idx * align;
    int32_t v0 = (bps == 8u) ? (((int32_t)p[0] - 128) << 8) : (bps == 16u) ? (int16_t)(p[0] | (p[1] << 8))
               : (bps == 24u) ? (int16_t)(p[1] | (p[2] << 8)) : (int16_t)(p[2] | (p[3] << 8));
    if (ch == 2u) {
        const uint8_t *p2 = p + (bps / 8u);
        int32_t v1 = (bps == 8u) ? (((int32_t)p2[0] - 128) << 8) : (bps == 16u) ? (int16_t)(p2[0] | (p2[1] << 8))
                   : (bps == 24u) ? (int16_t)(p2[1] | (p2[2] << 8)) : (int16_t)(p2[2] | (p2[3] << 8));
        v0 = (v0 + v1) >> 1;
    }
    return v0;
}

static int rl_r40_wav_to_f0_file(const uint8_t *wav, size_t len, const char *out_path)
{
    if (!wav || len < 44u || memcmp(wav, "RIFF", 4) != 0 || memcmp(wav + 8, "WAVE", 4) != 0) return -1;
    uint16_t ch = 0, align = 0, bps = 0; uint32_t sr = 0, d_off = 0, d_sz = 0;
    for (size_t pos = 12u; pos + 8u <= len; ) {
        uint32_t sz = (uint32_t)wav[pos+4] | ((uint32_t)wav[pos+5]<<8) | ((uint32_t)wav[pos+6]<<16) | ((uint32_t)wav[pos+7]<<24);
        if (pos + 8u + sz > len) break;
        if (memcmp(wav + pos, "fmt ", 4) == 0 && sz >= 16u) {
            if ((uint16_t)(wav[pos+8] | (wav[pos+9] << 8)) != 1u) return -2;
            ch = (uint16_t)(wav[pos+10] | (wav[pos+11] << 8)); align = (uint16_t)(wav[pos+20] | (wav[pos+21] << 8));
            sr = (uint32_t)wav[pos+12] | ((uint32_t)wav[pos+13]<<8) | ((uint32_t)wav[pos+14]<<16) | ((uint32_t)wav[pos+15]<<24);
            bps = (uint16_t)(wav[pos+22] | (wav[pos+23] << 8));
        } else if (memcmp(wav + pos, "data", 4) == 0 && sz > 0u) { d_off = (uint32_t)(pos + 8u); d_sz = sz; break; }
        pos += 8u + sz + (sz & 1u);
    }
    if ((ch != 1u && ch != 2u) || sr < 8000u || sr > 96000u || align == 0u || d_sz < align) return -3;
    const uint8_t *pcm = wav + d_off; uint32_t in_f = d_sz / align, peak = 0u, trim_f = 0u;
    int64_t dc_acc = 0;
    for (uint32_t i = 0u; i < in_f; ++i) dc_acc += rl_r59_pcm_frame(pcm, i, align, ch, bps);
    int32_t dc = (int32_t)(dc_acc / (int64_t)in_f);
    for (uint32_t i = 0u; i < in_f; ++i) {
        int32_t v = rl_r59_pcm_frame(pcm, i, align, ch, bps) - dc;
        uint32_t av = (uint32_t)(v < 0 ? -v : v); if (av > peak) peak = av;
    }
    uint32_t thr = (peak / 32u > 256u) ? (peak / 32u) : 256u;
    for (uint32_t i = 0u; i < in_f; ++i) {
        int32_t v = rl_r59_pcm_frame(pcm, i, align, ch, bps) - dc;
        if ((uint32_t)(v < 0 ? -v : v) >= thr) { trim_f = (i > sr / 1000u) ? (i - sr / 1000u) : 0u; break; }
    }
    if (trim_f > 0u && trim_f + 31u < in_f) { pcm += (size_t)trim_f * align; in_f -= trim_f; }
    uint32_t out_f = (uint32_t)(((uint64_t)in_f * 24000ULL) / sr);
    if (out_f == 0u) return -4;
    if (out_f > 49600u) out_f = 49600u;
    int32_t gain_q14 = (peak > 16128u) ? (int32_t)((16128ULL << 14) / peak) : 16384;
    uint32_t blocks = (out_f + 30u) / 31u;
    uint8_t *f0 = (uint8_t *)malloc(blocks * 32u);
    if (!f0) return -5;
    for (uint32_t b = 0u; b < blocks; ++b) {
        int32_t smp[31], max_a = 0;
        for (uint32_t k = 0u; k < 31u; ++k) {
            uint32_t oi = b * 31u + k;
            if (oi >= out_f) { smp[k] = 0; continue; }
            uint32_t i0 = (uint32_t)(((uint64_t)oi * sr) / 24000ULL), i1 = (uint32_t)(((uint64_t)(oi + 1u) * sr) / 24000ULL);
            if (i0 >= in_f) i0 = in_f - 1u;
            if (i1 <= i0) i1 = i0 + 1u;
            if (i1 > in_f) i1 = in_f;
            int32_t acc = 0; for (uint32_t j = i0; j < i1; ++j) acc += rl_r59_pcm_frame(pcm, j, align, ch, bps) - dc;
            int32_t v = (int32_t)(((int64_t)(acc / (int32_t)(i1 - i0)) * gain_q14) >> 14);
            smp[k] = v; int32_t av = v < 0 ? -v : v; if (av > max_a) max_a = av;
        }
        uint8_t *dst = f0 + b * 32u;
        if (max_a == 0) { memset(dst, 0, 32u); continue; }
        uint8_t sh = 0u; while (sh < 7u && ((max_a + ((1 << sh) >> 1)) >> sh) > 127) sh++;
        dst[0] = sh;
        int32_t half = sh ? (1 << (sh - 1u)) : 0;
        for (uint32_t k = 0u; k < 31u; ++k) {
            int32_t v = smp[k], q = (v >= 0) ? ((v + half) >> sh) : -(((-v) + half) >> sh);
            dst[1u + k] = (uint8_t)(int8_t)(q < -128 ? -128 : (q > 127 ? 127 : q));
        }
    }
    (void)mkdir("/tmp/astra_ramlive", 0755);
    int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { (void)write(fd, f0, blocks * 32u); close(fd); }
    free(f0);
    return (fd >= 0) ? 0 : -6;
}

#endif /* ZVE10_RAMLIVE */
#endif /* ASTRA_RAMLIVE_R40_SND_DATA_H */
