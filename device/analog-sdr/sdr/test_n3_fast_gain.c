/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "n3_fast_gain.h"
#include <assert.h>

int main(void)
{
    n3_gain_state s = {0, 12, 0};
    /* Synthetic scale only. No RF hardware involved. */
    assert(n3_gain_target(&s, 1535, 8192, 2048) == 12);
    s.index = n3_gain_target(&s, 1536, 8192, 2048);
    assert(s.index == 9);
    for (int i = 0; i < 29; ++i)
        assert(n3_gain_target(&s, 120, 8192, 2048) == 9);
    assert(n3_gain_target(&s, 512, 1024, 2048) == 9 && s.quiet_samples == 0);
    for (int i = 0; i < 30; ++i)
        s.index = n3_gain_target(&s, 120, 8192, 2048);
    assert(s.index == 10);
    assert(n3_gain_target(&s, 120, 30719, 2048) == 10);
    assert(n3_gain_target(&s, 120, 1, 2048) == 11);
    s.index = 1;
    assert(n3_gain_target(&s, 2047, 1, 2048) == 0);
    s.failed = 1;
    assert(n3_gain_target(&s, 2047, 8192, 2048) == 1);
    assert(n3_gain_reply(&s, 100) == 0xf8640000u);
    return 0;
}
