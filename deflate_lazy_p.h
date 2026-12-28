/* deflate_lazy_p.h -- Match choices shared by the deflate strategies
 *
 * Copyright (C) 2026 Nathan Moinvaziri
 * For conditions of distribution and use, see copyright notice in zlib.h
 */

#ifndef DEFLATE_LAZY_P_H
#define DEFLATE_LAZY_P_H

#include "deflate_p.h"
#include "functable.h"
#include "trees.h"
#include "zmemory.h"

#define UNUSED_SYM_BITS  13    /* price of a symbol that the previous block didn't use */

/* ===========================================================================
 * Prices in bits, from the code lengths of the previous block. They stay in the trees until the
 * current block is built, along with the guard that scan_tree() leaves after the last code.
 */
Z_FORCEINLINE static uint32_t sym_price(const ct_data *tree, uint32_t sym) {
    uint32_t bits = tree[sym].Len;
    return bits - 1 < MAX_BITS ? bits : UNUSED_SYM_BITS;
}

Z_FORCEINLINE static uint32_t lit_price(const deflate_state *s, unsigned char c) {
    return sym_price(s->dyn_ltree, c);
}

Z_FORCEINLINE static uint32_t match_price(const deflate_state *s, uint32_t len, uint32_t dist) {
    uint32_t lc = zng_length_code[len - STD_MIN_MATCH];
    uint32_t dc = d_code(dist - 1);
    return sym_price(s->dyn_ltree, lc + LITERALS + 1) + (uint32_t)extra_lbits[lc] +
           sym_price(s->dyn_dtree, dc) + (uint32_t)extra_dbits[dc];
}

/* ===========================================================================
 * Return true if a run of one byte starts at scan, and a literal followed by the rest of the run
 * at distance one costs less than the match.
 */
Z_FORCEINLINE static int run_beats_match(const deflate_state *s, const unsigned char *scan, uint32_t lookahead,
                                         uint32_t len, uint32_t dist) {
    if (LIKELY(zng_memread_8(scan) != scan[0] * UINT64_C(0x0101010101010101)) || lookahead < sizeof(uint64_t) ||
        len <= STD_MIN_MATCH || dist == 1)
        return 0;

    uint32_t run_len = FUNCTABLE_CALL(compare256)(scan + 3, scan + 2) + 2;
    if (MIN(run_len, lookahead - 1) < len - 1)
        return 0;
    return lit_price(s, scan[0]) + match_price(s, len - 1, 1) < match_price(s, len, dist);
}

/* ===========================================================================
 * Return true if literals cost less than the match, which only happens to short ones.
 */
Z_FORCEINLINE static int lits_beat_match(const deflate_state *s, const unsigned char *scan, uint32_t len, uint32_t dist) {
    if (LIKELY(len > 6))
        return 0;

    uint32_t bits = 0;
    for (uint32_t i = 0; i < len; i++)
        bits += lit_price(s, scan[i]);
    return bits < match_price(s, len, dist);
}

#endif
