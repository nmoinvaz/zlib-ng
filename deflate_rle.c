/* deflate_rle.c -- compress data using RLE strategy of deflation algorithm
 *
 * Copyright (C) 1995-2024 Jean-loup Gailly and Mark Adler
 * For conditions of distribution and use, see copyright notice in zlib.h
 */

#include "zbuild.h"
#include "deflate.h"
#include "deflate_p.h"
#include "functable.h"
#include "compare256_rle.h"

#if OPTIMAL_CMP == 8
#  define compare256_rle compare256_rle_8
#else
#  define compare256_rle compare256_rle_64
#endif

/* Count the literals before the next run. The count can stop short of the run.
 * Takes the byte before the first literal, and len bytes must follow it. */
static inline unsigned int count_lits(const unsigned char *prev, unsigned int len) {
    unsigned int n = 0;
#if OPTIMAL_CMP == 64
    /* A byte of diff is zero where a byte repeats, so a run starts at three zeros in a row */
    for (; n + 8 <= len; n += 6) {
        uint64_t diff = Z_U64_FROM_LE(zng_memread_8(prev + n) ^ zng_memread_8(prev + n + 1));
        diff |= diff >> 8 | diff >> 16 | 0xffff000000000000;
        diff = (diff - 0x0101010101010101) & ~diff & 0x8080808080808080;
        if (diff)
            return n + (zng_ctz64(diff) >> 3);
    }
#else
    Z_UNUSED(prev);
    Z_UNUSED(len);
#endif
    return n;
}

/* ===========================================================================
 * For Z_RLE, simply look for runs of bytes, generate matches only of distance
 * one.  Do not maintain a hash table.  (It will be regenerated if this run of
 * deflate switches away from Z_RLE.)
 */
Z_INTERNAL block_state deflate_rle(deflate_state *s, int flush) {
    unsigned char *window = s->window;
    unsigned char *scan;            /* scan goes up to strend for length of run */
    int bflush = 0;                 /* set if current block must be flushed */
    uint32_t match_len = 0;
    unsigned int lookahead = s->lookahead;
    unsigned int strstart = s->strstart;
    unsigned char *sym_buf;
    unsigned int sym_next;
    unsigned int sym_end;

    TALLY_LOAD(s);

    for (;;) {
        /* Make sure that we always have enough lookahead, except
         * at the end of the input file. We need STD_MAX_MATCH bytes
         * for the longest run, plus one for the unrolled loop.
         */
        if (UNLIKELY(lookahead <= STD_MAX_MATCH)) {
            s->lookahead = lookahead;
            s->strstart = strstart;
            PREFIX(fill_window)(s);
            lookahead = s->lookahead;
            strstart = s->strstart;
            TALLY_LOAD(s);
            if (UNLIKELY(lookahead <= STD_MAX_MATCH && flush == Z_NO_FLUSH))
                return need_more;
            if (UNLIKELY(lookahead == 0))
                break; /* flush the current block */
        }

        /* See how many literals come before the next run, or how many times the previous byte repeats */
        unsigned int lits = 0;
        if (LIKELY(lookahead >= STD_MIN_MATCH && strstart > 0)) {
            scan = window + strstart - 1;
            /* Stop where the window is refilled, since a refill can end the block */
            if (LIKELY(lookahead > STD_MAX_MATCH))
                lits = count_lits(scan, MIN(lookahead - STD_MAX_MATCH, zng_tr_tally_space(s)));
            if (lits == 0 && scan[0] == scan[1] && scan[1] == scan[2]) {
                match_len = compare256_rle(scan, scan+3)+2;
                match_len = MIN(match_len, lookahead);
            }
            Assert(scan+match_len <= window + s->window_size - 1, "wild scan");
        }

        /* Emit match if have run of STD_MIN_MATCH or longer, else emit literals */
        if (match_len >= STD_MIN_MATCH) {
            Assert(strstart <= UINT16_MAX, "strstart should fit in uint16_t");
            check_match(s, strstart, strstart - 1, match_len);

            bflush = zng_tr_tally_dist_local(s, sym_buf, &sym_next, sym_end, 1, match_len - STD_MIN_MATCH);

            lookahead -= match_len;
            strstart += match_len;
            match_len = 0;
        } else if (lits > 0) {
            zng_tr_tally_lit_bulk(s, window + strstart, lits);
            TALLY_LOAD(s);
            bflush = sym_next == sym_end;
            lookahead -= lits;
            strstart += lits;
        } else {
            /* No match, output a literal byte */
            bflush = zng_tr_tally_lit_local(s, sym_buf, &sym_next, sym_end, window[strstart]);
            lookahead--;
            strstart++;
        }
        if (bflush) {
            s->lookahead = lookahead;
            s->strstart = strstart;
            FLUSH_BLOCK(s, window, 0);
            TALLY_LOAD(s);
        }
    }
    s->lookahead = lookahead;
    s->strstart = strstart;
    s->insert = 0;
    if (flush == Z_FINISH) {
        FLUSH_BLOCK(s, window, 1);
        return finish_done;
    }
    if (s->sym_next)
        FLUSH_BLOCK(s, window, 0);
    return block_done;
}
