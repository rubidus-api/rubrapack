#ifndef PROVEN_SYS_MP_H
#define PROVEN_SYS_MP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One row of a multi-precision product on the processor's own instructions (x86-64 with BMI2 and
 * ADX). Constant time: the same instructions for every value. */

/* Whether proven_sys_mp_addmul may be called. The answer does not change while the process runs. */
bool proven_sys_mp_available(void);

/* t[0..n) += a[0..n) * b; what carries out of t[n - 1] is returned. Any n. */
uint64_t proven_sys_mp_addmul(uint64_t *t, const uint64_t *a, size_t n, uint64_t b);

#endif /* PROVEN_SYS_MP_H */
