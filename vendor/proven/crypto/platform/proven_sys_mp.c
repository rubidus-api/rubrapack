#include "proven_sys_mp.h"

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) && !defined(PROVEN_SYS_MP_DISABLE)

/* ADX (CPUID leaf 7, EBX bit 19) has no name in every compiler's __builtin_cpu_supports. */
#include <cpuid.h>

bool proven_sys_mp_available(void) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d)) return false;
    return (b >> 8 & 1u) != 0 && (b >> 19 & 1u) != 0;            /* BMI2, ADX */
}

/* Limb k: a_k * b, plus the high half of the limb before (the CF chain), plus t_k (the OF chain).
 * The two chains do not wait for each other, and MULX touches neither flag. */
#define MP_LIMB(k, hi, prev) \
    "mulx " #k "(%[a]), %[lo], %[" #hi "]\n\t" \
    "adcx %[" #prev "], %[lo]\n\t" \
    "adox " #k "(%[t]), %[lo]\n\t" \
    "mov %[lo], " #k "(%[t])\n\t"

uint64_t proven_sys_mp_addmul(uint64_t *t, const uint64_t *a, size_t n, uint64_t b) {
    uint64_t carry = 0, hi, lo, zero;
    for (; n >= 8; n -= 8, t += 8, a += 8) {
        __asm__ (
            "xor %k[zero], %k[zero]\n\t"                          /* both flags clear */
            MP_LIMB(0, hi, carry) MP_LIMB(8, carry, hi) MP_LIMB(16, hi, carry) MP_LIMB(24, carry, hi)
            MP_LIMB(32, hi, carry) MP_LIMB(40, carry, hi) MP_LIMB(48, hi, carry) MP_LIMB(56, carry, hi)
            "adcx %[zero], %[carry]\n\t"
            "adox %[zero], %[carry]\n\t"
            : [carry] "+&r" (carry), [hi] "=&r" (hi), [lo] "=&r" (lo), [zero] "=&r" (zero)
            : [a] "r" (a), [t] "r" (t), "d" (b)
            : "cc", "memory");
    }
    if (n >= 4) {
        __asm__ (
            "xor %k[zero], %k[zero]\n\t"
            MP_LIMB(0, hi, carry) MP_LIMB(8, carry, hi) MP_LIMB(16, hi, carry) MP_LIMB(24, carry, hi)
            "adcx %[zero], %[carry]\n\t"
            "adox %[zero], %[carry]\n\t"
            : [carry] "+&r" (carry), [hi] "=&r" (hi), [lo] "=&r" (lo), [zero] "=&r" (zero)
            : [a] "r" (a), [t] "r" (t), "d" (b)
            : "cc", "memory");
        n -= 4; t += 4; a += 4;
    }
    __extension__ typedef unsigned __int128 wide;
    for (; n > 0; --n, ++t, ++a) {
        const wide v = (wide)*a * b + *t + carry;
        *t = (uint64_t)v;
        carry = (uint64_t)(v >> 64);
    }
    return carry;
}

#else

bool proven_sys_mp_available(void) { return false; }
uint64_t proven_sys_mp_addmul(uint64_t *t, const uint64_t *a, size_t n, uint64_t b) { (void)t; (void)a; (void)n; (void)b; return 0; }

#endif
