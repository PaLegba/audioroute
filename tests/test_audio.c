#include "audio.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    int16_t buf[8];
    int16_t in[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    int16_t out[8];
    ArRing q;

    ar_ring_init(&q, buf, 4);
    ar_ring_write(&q, in, 4);
    assert(q.count == 4);

    ar_ring_read(&q, out, 2);
    assert(out[0] == 1 && out[1] == 2 && out[2] == 3 && out[3] == 4);
    assert(q.count == 2);

    /* Wrap around the end of the ring. */
    {
        int16_t more[4] = { 9, 10, 11, 12 };
        ar_ring_write(&q, more, 2); /* two frames: 9,10 and 11,12 */
    }
    memset(out, 0, sizeof(out));
    ar_ring_read(&q, out, 4);
    assert(out[0] == 5 && out[1] == 6 && out[2] == 7 && out[3] == 8);
    assert(out[4] == 9 && out[5] == 10 && out[6] == 11 && out[7] == 12);

    /* Overflow keeps the newest cap frames. */
    {
        int16_t more[8] = { 11, 12, 13, 14, 15, 16, 17, 18 };
        ar_ring_init(&q, buf, 4);
        ar_ring_write(&q, in, 4);
        ar_ring_write(&q, more, 4);
        memset(out, 0, sizeof(out));
        ar_ring_read(&q, out, 4);
        assert(out[0] == 11 && out[1] == 12 && out[2] == 13 &&
               out[3] == 14);
        assert(out[4] == 15 && out[5] == 16 && out[6] == 17 &&
               out[7] == 18);
    }

    /* Underrun returns zeros in the tail. */
    ar_ring_init(&q, buf, 4);
    ar_ring_write(&q, in, 1);
    memset(out, 0x7f, sizeof(out));
    ar_ring_read(&q, out, 2);
    assert(out[0] == 1 && out[1] == 2 && out[2] == 0 && out[3] == 0);

    /* Mixing, gain and saturation. */
    {
        int16_t dst[2] = { 32000, -32000 };
        int16_t src[2] = { 32000, -32000 };
        int16_t d2[2] = { 100, -100 };
        int16_t s2[2] = { 100, -100 };

        ar_mix_add(dst, src, 1, 65536);
        assert(dst[0] == 32767 && dst[1] == -32768);
        ar_mix_add(d2, s2, 1, 32768);
        assert(d2[0] == 150 && d2[1] == -150);
    }
    assert(ar_db_to_q16(0.0f) == 65536);
    assert(abs(ar_db_to_q16(-6.0206f) - 32768) < 2);
    assert(ar_db_to_q16(-1000.0f) == ar_db_to_q16(-60.0f));

    puts("test_audio: ok");
    return 0;
}
