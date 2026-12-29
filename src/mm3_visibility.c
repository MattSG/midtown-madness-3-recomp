/* The plane-list/OBB visibility test was a measured guest CPU hotspot.
 * Its leaf body has a statically balanced x87 stack: keep those seven scratch
 * slots in native scalar locals, instead of rotating the TLS stack on every
 * arithmetic instruction. The operation order, precision-control rounding,
 * guest scratch writes, status word and register/stack effects remain exact.
 * Do not enable fast-math or replace the ordered sums with dot-product/FMA.
 * tests/mm3_visibility_regression.py compares the complete machine state with
 * the generated Xbox function, including all eight (also popped) x87 slots.
 */
#include "recomp_types.h"
#include "mods/split_screen.h"

#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#define VISIBILITY_SSE 1

/* Every element zero or between 2^-40 and 2^40: then no product or sum of the test leaves a float's normal
 * range, and with the x87 at 24 bits (the title's setting) each of its operations is one float operation. */
static int plain_floats(__m128 v)
{
    __m128 a = _mm_andnot_ps(_mm_set1_ps(-0.0f), v);
    __m128 in = _mm_and_ps(_mm_cmpge_ps(a, _mm_set1_ps(9.094947e-13f)), _mm_cmple_ps(a, _mm_set1_ps(1.0995116e12f)));
    return _mm_movemask_ps(_mm_or_ps(in, _mm_cmpeq_ps(a, _mm_setzero_ps()))) == 15;
}
#endif

void sub_001C793A(void)
{
    const unsigned top = (unsigned)g_fp_top;
    double f1 = g_fp_stack[(top + 1) & 7u];
    double f2 = g_fp_stack[(top + 2) & 7u];
    double f3 = g_fp_stack[(top + 3) & 7u];
    double f4 = g_fp_stack[(top + 4) & 7u];
    double f5 = g_fp_stack[(top + 5) & 7u];
    double f6, f7;
    uint32_t frame = g_ebp, count;

    PUSH32(g_esp, frame);
    frame = g_esp;
    g_ebp = g_seh_ebp = frame;
    g_esp -= 0x34;
    f7 = MEMF(g_ecx + 0x30);
    PUSH32(g_esp, g_esi);
    g_esi = 0;
    count = MEM32(frame + 8);

    /* Scale the three oriented axes by the box half-extents. Keep the float
     * stores/reloads: the guest rounds these before the per-plane products. */
    f6 = RECOMP_FP_PC(f7 * MEMF(g_ecx));
    MEMF(frame - 52) = (float)f6;
    f6 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 4));
    MEMF(frame - 48) = (float)f6;
    f7 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 8));
    MEMF(frame - 44) = (float)f7;
    f7 = MEMF(g_ecx + 0x34);
    f6 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 0xC));
    MEMF(frame - 40) = (float)f6;
    f6 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 0x10));
    MEMF(frame - 36) = (float)f6;
    f7 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 0x14));
    MEMF(frame - 32) = (float)f7;
    f7 = MEMF(g_ecx + 0x38);
    f6 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 0x18));
    MEMF(frame - 28) = (float)f6;
    f6 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 0x1C));
    MEMF(frame - 24) = (float)f6;
    f7 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 0x20));
    MEMF(frame - 20) = (float)f7;
    if (!count) goto accepted;

#ifdef VISIBILITY_SSE
    /* The centre's distance and the three axes' projections side by side, the terms added in the retail
     * Z, Y, X order. The first plane out of range continues in the scalar loop below. */
    if (!(g_fp_control_word & 0x300u)) {
        const __m128 vx = _mm_setr_ps(MEMF(g_ecx + 0x24), MEMF(frame - 28), MEMF(frame - 40), MEMF(frame - 52));
        const __m128 vy = _mm_setr_ps(MEMF(g_ecx + 0x28), MEMF(frame - 24), MEMF(frame - 36), MEMF(frame - 48));
        const __m128 vz = _mm_setr_ps(MEMF(g_ecx + 0x2C), MEMF(frame - 20), MEMF(frame - 32), MEMF(frame - 44));
        int ok = plain_floats(vx) && plain_floats(vy) && plain_floats(vz);
        while (ok) {
            const __m128 plane = _mm_loadu_ps((const float *)XBOX_PTR(g_edx));
            float s[4], x[4], n[4], centre, reach;
            int out;
            __m128 px;
            if (!plain_floats(plane)) break;
            px = _mm_mul_ps(_mm_shuffle_ps(plane, plane, 0x00), vx);
            _mm_storeu_ps(s, _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(plane, plane, 0xAA), vz),
                                                   _mm_mul_ps(_mm_shuffle_ps(plane, plane, 0x55), vy)), px));
            _mm_storeu_ps(n, plane);
            centre = s[0] + n[3];
            reach = (fabsf(s[1]) + fabsf(s[2])) + fabsf(s[3]);
            out = -reach <= centre;
            if (!out) {
                ++g_esi;
                g_edx += 0x10;
                if (g_esi < MEM32(frame + 8)) continue;
            }
            /* What the last plane tested leaves behind. */
            _mm_storeu_ps(x, px);
            MEMF(frame - 16) = n[0];
            MEMF(frame - 12) = n[1];
            MEMF(frame - 8) = n[2];
            MEMF(frame - 4) = fabsf(s[3]);
            f1 = x[3]; f2 = fabsf(s[3]); f3 = -reach; f4 = centre;
            f5 = n[2]; f6 = n[1]; f7 = fabsf(s[1]);
            g_fp_cmp = RECOMP_FCMP(f3, f4);
            g_fp_cc = RECOMP_FCMP_CC(g_fp_cmp);
            g_eax = (g_eax & 0xFFFF0000u) |
                (uint16_t)((((top + 6) & 7u) << 11) | g_fp_cc);
            if (!out) goto accepted;
            SET_LO8(g_eax, 0);
            goto finished;
        }
    }
#endif

    do {
        f7 = MEMF(g_edx);
        MEMF(frame - 16) = (float)f7;
        f6 = MEMF(g_edx + 4);
        MEMF(frame - 12) = (float)f6;
        f5 = MEMF(g_edx + 8);
        MEMF(frame - 8) = (float)f5;

        /* Signed plane distance of the center, in the retail Z,Y,X order. */
        f4 = RECOMP_FP_PC(f5 * MEMF(g_ecx + 0x2C));
        f3 = RECOMP_FP_PC(f6 * MEMF(g_ecx + 0x28));
        f4 = RECOMP_FP_PC(f4 + f3);
        f3 = RECOMP_FP_PC(f7 * MEMF(g_ecx + 0x24));
        f4 = RECOMP_FP_PC(f4 + f3);
        f4 = RECOMP_FP_PC(f4 + MEMF(g_edx + 0xC));

        /* Projected radius: sum the absolute projections of each box axis.
         * f1..f7 retain the exact final contents of the guest scratch slots. */
        f3 = RECOMP_FP_PC(f5 * MEMF(frame - 20));
        f2 = RECOMP_FP_PC(f6 * MEMF(frame - 24));
        f3 = RECOMP_FP_PC(f3 + f2);
        f2 = RECOMP_FP_PC(f7 * MEMF(frame - 28));
        f3 = RECOMP_FP_PC(f3 + f2);
        f3 = fabs(f3);
        f7 = f3;
        f2 = RECOMP_FP_PC((double)MEMF(frame - 8) * MEMF(frame - 32));
        f1 = RECOMP_FP_PC((double)MEMF(frame - 12) * MEMF(frame - 36));
        f2 = RECOMP_FP_PC(f2 + f1);
        f1 = RECOMP_FP_PC((double)MEMF(frame - 16) * MEMF(frame - 40));
        f2 = RECOMP_FP_PC(f2 + f1);
        f2 = fabs(f2);
        MEMF(frame - 4) = (float)f2;
        f3 = RECOMP_FP_PC(f3 + f2);
        f2 = RECOMP_FP_PC((double)MEMF(frame - 8) * MEMF(frame - 44));
        f1 = RECOMP_FP_PC((double)MEMF(frame - 12) * MEMF(frame - 48));
        f2 = RECOMP_FP_PC(f2 + f1);
        f1 = RECOMP_FP_PC((double)MEMF(frame - 16) * MEMF(frame - 52));
        f2 = RECOMP_FP_PC(f2 + f1);
        f2 = fabs(f2);
        MEMF(frame - 4) = (float)f2;
        f3 = RECOMP_FP_PC(f3 + f2);
        f3 = -f3;
        g_fp_cmp = RECOMP_FCMP(f3, f4);
        g_fp_cc = RECOMP_FCMP_CC(g_fp_cmp);
        g_eax = (g_eax & 0xFFFF0000u) |
            (uint16_t)((((top + 6) & 7u) << 11) | g_fp_cc);
        if (!RECOMP_PARITY8(HI8(g_eax) & 0x41)) {
            SET_LO8(g_eax, 0);
            goto finished;
        }
        ++g_esi;
        g_edx += 0x10;
    } while (g_esi < MEM32(frame + 8));

accepted:
    SET_LO8(g_eax, 1);
finished:
    POP32(g_esp, g_esi);
    g_esp = frame;
    POP32(g_esp, frame);
    g_ebp = g_seh_ebp = frame;
    g_esp += 8; /* ret 4 */
    g_fp_stack[(top + 1) & 7u] = f1;
    g_fp_stack[(top + 2) & 7u] = f2;
    g_fp_stack[(top + 3) & 7u] = f3;
    g_fp_stack[(top + 4) & 7u] = f4;
    g_fp_stack[(top + 5) & 7u] = f5;
    g_fp_stack[(top + 6) & 7u] = f6;
    g_fp_stack[(top + 7) & 7u] = f7;
}

/* sub_001A67BA without its size check: is the box at ecx hidden behind any of the level's occluders? One call
 * of the leaf per occluder, and a dense city has many of them, nearly all "no". Those are found here with the
 * box's axes scaled once (Washington asked the leaf 40,000 times an update); the leaf still runs for the first that may hide the box, or the last, and leaves
 * behind exactly what the retail loop would. 0: not handled, nothing touched. */
int mm3_occluder_test(void)
{
    uint32_t group, count, at, n = 0;
    if (MEM8(g_esp + 4)) return 0;
    PUSH32(g_esp, g_ebx);
    PUSH32(g_esp, g_esi);
    if ((int32_t)g_eax < 0) g_eax = MEM32(g_edx + 0xD8);
    g_eax = MM3_SPLIT_SLOT(g_eax);
    group = g_eax + g_edx + 0x24;
    PUSH32(g_esp, g_edi);
    g_edx = group;
    g_edi = count = MEM32(group + 8);
    SET_LO8(g_eax, 0);
    if (count) {
        at = MEM32(group) + 4;
#ifdef VISIBILITY_SSE
        if (g_fp_control_word & 0x300u) {       /* sums in doubles: how the title runs */
            float axis[9];
            __m128d x01, x23, y01, y23, z01, z23;
            const __m128d sign = _mm_set1_pd(-0.0);
            uint32_t i;
            for (i = 0; i < 9; ++i) axis[i] = (float)((double)MEMF(g_ecx + 0x30 + 4 * (i / 3)) * MEMF(g_ecx + 4 * i));
            x01 = _mm_setr_pd(MEMF(g_ecx + 0x24), axis[6]); x23 = _mm_setr_pd(axis[3], axis[0]);
            y01 = _mm_setr_pd(MEMF(g_ecx + 0x28), axis[7]); y23 = _mm_setr_pd(axis[4], axis[1]);
            z01 = _mm_setr_pd(MEMF(g_ecx + 0x2C), axis[8]); z23 = _mm_setr_pd(axis[5], axis[2]);
            /* An empty list hides everything and leaves the previous one's scratch: never step onto one. */
            for (; n + 1 < count && MEM32(at + 0x30C + 0x180); ++n, at += 0x30C) {
                const uint32_t planes = MEM32(at + 0x180);
                for (i = 0; i < planes; ++i) {
                    const __m128 plane = _mm_loadu_ps((const float *)XBOX_PTR(at + i * 0x10));
                    const __m128d xy = _mm_cvtps_pd(plane), zw = _mm_cvtps_pd(_mm_movehl_ps(plane, plane));
                    const __m128d px = _mm_unpacklo_pd(xy, xy), py = _mm_unpackhi_pd(xy, xy), pz = _mm_unpacklo_pd(zw, zw);
                    /* The leaf's order: Z, Y, X; then the three projections, the one of 0x18 first. */
                    const __m128d s01 = _mm_add_pd(_mm_add_pd(_mm_mul_pd(pz, z01), _mm_mul_pd(py, y01)), _mm_mul_pd(px, x01));
                    const __m128d s23 = _mm_andnot_pd(sign, _mm_add_pd(_mm_add_pd(_mm_mul_pd(pz, z23), _mm_mul_pd(py, y23)), _mm_mul_pd(px, x23)));
                    const __m128d centre = _mm_add_sd(s01, _mm_unpackhi_pd(zw, zw));
                    const __m128d reach = _mm_add_sd(_mm_add_sd(_mm_andnot_pd(sign, _mm_unpackhi_pd(s01, s01)), s23), _mm_unpackhi_pd(s23, s23));
                    if (_mm_comile_sd(_mm_xor_pd(sign, reach), centre)) break;      /* not behind this plane */
                }
                if (i >= planes) break;
            }
        }
#endif
        for (; n < count; ++n, at += 0x30C) {
            g_ebx = n;
            g_esi = at;
            PUSH32(g_esp, MEM32(at + 0x180));
            g_edx = at;
            g_seh_ebp = g_ebp;
            PUSH32(g_esp, 0x001A685Au);
            sub_001C793A();
            if (LO8(g_eax)) break;
        }
    }
    POP32(g_esp, g_edi);
    POP32(g_esp, g_esi);
    POP32(g_esp, g_ebx);
    g_seh_ebp = g_ebp;
    g_esp += 8; /* ret 4 */
    return 1;
}
