/* deflate_lazy_p.h -- Match choices shared by the deflate strategies
 *
 * Copyright (C) 2026 Nathan Moinvaziri
 * For conditions of distribution and use, see copyright notice in zlib.h
 */

#ifndef DEFLATE_LAZY_P_H
#define DEFLATE_LAZY_P_H

#include "deflate_p.h"
#include "fallback_builtins.h"
#include "functable.h"
#include "insert_string_p.h"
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

/* ===========================================================================
 * Return true if the match one position past strstart beats the pending match, which starts one
 * position before it.
 */
Z_FORCEINLINE static int lazy_probe(deflate_state *s, const unsigned char *window, longest_match_func longest_match) {
    uint32_t prev_length = s->prev_length;

    /* Stop when fewer than one probe in 16 pays off in this block */
    if (s->lookahead < MIN_LOOKAHEAD || prev_length >= s->max_lazy_match ||
        (s->probes >= 256 && s->probe_hits * 16 < s->probes))
        return 0;

    const int roll = s->level >= MIN_ROLL_LEVEL;
    uint32_t next = s->strstart + 1;
    uint32_t hash;
    if (roll)
        hash = update_hash_roll(s->ins_h, window[next + STD_MIN_MATCH - 1]);
    else
        UPDATE_HASH_KNUTH(hash, Z_U32_FROM_LE(zng_memread_4(window + next)));

    /* The hash of strstart + 1 is only looked up, the next iteration inserts it */
    uint32_t hash_head = s->head[hash];
    int64_t dist = (int64_t)next - hash_head;
    if (dist > MAX_DIST(s) || dist <= 0 || hash_head == 0)
        return 0;

    uint32_t match_start = s->match_start;
    s->strstart++;
    s->lookahead--;
    uint32_t len = longest_match(s, hash_head);
    s->strstart--;
    s->lookahead++;
    uint32_t next_dist = next - s->match_start;
    s->match_start = match_start;
    s->probes++;

    if (len <= prev_length || (len <= 5 && s->strategy == Z_FILTERED))
        return 0;

    /* Count four bits for each byte of length, and one less for each doubling of the distance */
    uint32_t prev_dist = s->strstart - 1 - s->prev_match;
    int gain = 4 * (int)(len - prev_length) + (int)zng_clz32(next_dist) - (int)zng_clz32(prev_dist);
    if (gain <= (roll ? 6 : 10))
        return 0;
    s->probe_hits++;
    return 1;
}

#endif
