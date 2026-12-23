/* Small, dependency-free audio primitives used by the router.
 * Everything is interleaved stereo S16_LE at a fixed rate. */
#ifndef AUDIROUTE_AUDIO_H
#define AUDIROUTE_AUDIO_H

#include <math.h>
#include <stdint.h>
#include <string.h>

/* Ring buffer measured in frames (a frame is 2 int16_t samples).
 * shortcut: clock drift is corrected by dropping/inserting at the ring edges;
 * add a real ASRC if that ever becomes audible. */
typedef struct {
    int16_t *buf;
    int cap;
    int r;
    int count;
} ArRing;

static inline void ar_ring_init(ArRing *q, int16_t *buf, int cap)
{
    q->buf = buf;
    q->cap = cap;
    q->r = 0;
    q->count = 0;
}

static inline void ar_ring_clear(ArRing *q)
{
    q->r = 0;
    q->count = 0;
}

/* Write frames; if the ring would overflow, the oldest frames are dropped.
 * This is the clock-drift correction: a route ring is an elastic buffer. */
static inline void ar_ring_write(ArRing *q, const int16_t *src, int frames)
{
    int start, first;

    if (frames <= 0 || q->cap <= 0)
        return;
    if (frames > q->cap) {
        src += (frames - q->cap) * 2;
        frames = q->cap;
    }
    if (q->count + frames > q->cap) {
        int drop = q->count + frames - q->cap;
        q->r = (q->r + drop) % q->cap;
        q->count -= drop;
    }
    start = (q->r + q->count) % q->cap;
    first = frames < q->cap - start ? frames : q->cap - start;
    memcpy(q->buf + start * 2, src, (size_t)first * 2 * sizeof(int16_t));
    if (frames > first)
        memcpy(q->buf, src + first * 2,
               (size_t)(frames - first) * 2 * sizeof(int16_t));
    q->count += frames;
}

/* Read up to frames; the remainder of dst is zero-filled (silence). */
static inline int ar_ring_read(ArRing *q, int16_t *dst, int frames)
{
    int n, start, first;

    if (frames <= 0)
        return 0;
    n = frames < q->count ? frames : q->count;
    start = q->r;
    first = n < q->cap - start ? n : q->cap - start;
    if (n > 0) {
        memcpy(dst, q->buf + start * 2, (size_t)first * 2 * sizeof(int16_t));
        if (n > first)
            memcpy(dst + first * 2, q->buf,
                   (size_t)(n - first) * 2 * sizeof(int16_t));
        q->r = (q->r + n) % q->cap;
        q->count -= n;
    }
    if (n < frames)
        memset(dst + n * 2, 0, (size_t)(frames - n) * 2 * sizeof(int16_t));
    return n;
}

static inline int16_t ar_clamp16(int32_t v)
{
    return v < -32768 ? -32768 : v > 32767 ? 32767 : (int16_t)v;
}

/* dst += src * gain. gain_q16 is linear gain in Q16 (0 dB == 65536). */
static inline void ar_mix_add(int16_t *dst, const int16_t *src, int frames,
                              int gain_q16)
{
    int i, n = frames * 2;

    for (i = 0; i < n; i++) {
        int32_t v = dst[i] + (int32_t)(((int64_t)src[i] * gain_q16) >> 16);
        dst[i] = ar_clamp16(v);
    }
}

/* dB -> linear Q16, clamped to [-60, +12] dB to keep the mixer sane. */
static inline int ar_db_to_q16(float db)
{
    float g;
    int q;

    if (db < -60.0f)
        db = -60.0f;
    if (db > 12.0f)
        db = 12.0f;
    g = powf(10.0f, db / 20.0f);
    q = (int)(g * 65536.0f + 0.5f);
    return q < 0 ? 0 : q;
}

#endif
