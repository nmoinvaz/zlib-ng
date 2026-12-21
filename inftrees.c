/* inftrees.c -- generate Huffman trees for efficient decoding
 * Copyright (C) 1995-2026 Mark Adler
 * For conditions of distribution and use, see copyright notice in zlib.h
 */

#include "zbuild.h"
#include "zmemory.h"
#include "zutil.h"
#include "inftrees.h"
#include "inflate_p.h"
#include "fallback_builtins.h"

#if defined(__SSE2__)
#  include "arch/x86/x86_intrins.h"
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
#  include "arch/arm/neon_intrins.h"
#elif defined(__ALTIVEC__)
#  include "arch/power/power_intrins.h"
#endif

Z_INTERNAL const char PREFIX(inflate_copyright)[] = " inflate 1.3.2 Copyright 1995-2026 Mark Adler ";
/*
  If you use the zlib library in a product, an acknowledgment is welcome
  in the documentation of your product. If for some reason you cannot
  include such an acknowledgment, I would appreciate that you keep this
  copyright string in the executable of your product.
 */

/* Share of the 2^MAX_BITS code space that must sit above MAX_LEN_ROOT_BITS-1 bits before the
   larger literal/length root table is worth building. */
#define ROOT_GROW_MIN_SPACE ((1U << MAX_BITS) / 256)

/* Count number of codes for each code length. */
static inline void count_lengths(uint16_t *lens, int codes, uint16_t *count) {
    /* IBM...made some weird choices for VSX/VMX. Basically vec_ld has an inherent
     * endianness but we don't want to force VSX to be needed */
    static const ALIGNED_(16) uint8_t one[256] = {
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1
    };

#if defined(__ALTIVEC__)
    vector unsigned char s1 = vec_splat_u8(0);
    vector unsigned char s2 = vec_splat_u8(0);

    if (codes & 1) {
        s1 = vec_ld(16 * lens[0], one);
        --codes;
        ++lens;
    }

    while (codes) {
        s1 = vec_add(s1, vec_ld(16 * lens[0], one));
        s2 = vec_add(s2, vec_ld(16 * lens[1], one));
        codes -= 2;
        lens += 2;
    }

    vector unsigned short sum_lo = vec_add(vec_unpackh(s1), vec_unpackh(s2));
    vector unsigned short sum_hi = vec_add(vec_unpackl(s1), vec_unpackl(s2));

    vec_st(sum_lo, 0, &count[0]);
    vec_st(sum_hi, 0, &count[8]);

#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
    int sym;
    uint8x16_t s1 = vdupq_n_u8(0);
    uint8x16_t s2 = vdupq_n_u8(0);

    if (codes & 1) {
        s1 = vld1q_u8(&one[16 * lens[0]]);
    }
    for (sym = codes & 1; sym < codes; sym += 2) {
        s1 = vaddq_u8(s1, vld1q_u8(&one[16 * lens[sym]]));
        s2 = vaddq_u8(s2, vld1q_u8(&one[16 * lens[sym+1]]));
    }

    vst1q_u16(&count[0], vaddl_u8(vget_low_u8(s1), vget_low_u8(s2)));
    vst1q_u16(&count[8], vaddl_u8(vget_high_u8(s1), vget_high_u8(s2)));

#elif defined(__SSE2__)
    int sym;
    __m128i s1 = _mm_setzero_si128();
    __m128i s2 = _mm_setzero_si128();

    if (codes & 1) {
        s1 = _mm_load_si128((const __m128i*)&one[16 * lens[0]]);
    }
    for (sym = codes & 1; sym < codes; sym += 2) {
        s1 = _mm_add_epi8(s1, _mm_load_si128((const __m128i*)&one[16 * lens[sym]]));  // vaddq_u8
        s2 = _mm_add_epi8(s2, _mm_load_si128((const __m128i*)&one[16 * lens[sym+1]]));
    }

#  if defined(__AVX2__)
    __m256i w1 = _mm256_cvtepu8_epi16(s1);
    __m256i w2 = _mm256_cvtepu8_epi16(s2);
    __m256i sum = _mm256_add_epi16(w1, w2);

    _mm256_storeu_si256((__m256i*)&count[0], sum);
#  else
    __m128i zero = _mm_setzero_si128();

    __m128i s1_lo = _mm_unpacklo_epi8(s1, zero);
    __m128i s2_lo = _mm_unpacklo_epi8(s2, zero);
    __m128i sum_lo = _mm_add_epi16(s1_lo, s2_lo);
    _mm_storeu_si128((__m128i*)&count[0], sum_lo);

    __m128i s1_hi = _mm_unpackhi_epi8(s1, zero);
    __m128i s2_hi = _mm_unpackhi_epi8(s2, zero);
    __m128i sum_hi = _mm_add_epi16(s1_hi, s2_hi);
    _mm_storeu_si128((__m128i*)&count[8], sum_hi);
#  endif
#else
    int len, sym;
    for (len = 0; len <= MAX_BITS; len++)
        count[len] = 0;
    for (sym = 0; sym < codes; sym++)
        count[lens[sym]]++;
    Z_UNUSED(one);
#endif
}

static const uint16_t lbase[31] = { /* Length codes 257..285 base */
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258, 0, 0};
static const uint16_t lext[31] = { /* Length codes 257..285 extra */
    16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 18, 18, 18, 18,
    19, 19, 19, 19, 20, 20, 20, 20, 21, 21, 21, 21, 16, 199, 75};
static const uint16_t dbase[32] = { /* Distance codes 0..29 base */
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
    8193, 12289, 16385, 24577, 0, 0};
static const uint16_t dext[32] = { /* Distance codes 0..29 extra */
    16, 16, 16, 16, 17, 17, 18, 18, 19, 19, 20, 20, 21, 21, 22, 22,
    23, 23, 24, 24, 25, 25, 26, 26, 27, 27,
    28, 28, 29, 29, 64, 64};

/*
   Build a set of tables to decode the provided canonical Huffman code.
   The code lengths are lens[0..codes-1].  The result starts at *table,
   whose indices are 0..2^bits-1.  work is a writable array of at least
   lens shorts, which is used as a work area.  type is the type of code
   to be generated, CODES, LENS, or DISTS.  On return, zero is success,
   -1 is an invalid code, and +1 means that ENOUGH isn't enough.  table
   on return points to the next available entry's address.  bits is the
   requested root table index bits, and on return it is the actual root
   table index bits.  It will differ if the request is greater than the
   longest code or if it is less than the shortest code.
 */
int Z_INTERNAL zng_inflate_table(codetype type, uint16_t *lens, unsigned codes,
                                 code * *table, unsigned *bits, uint16_t *work, uint16_t *revs) {
    unsigned len;                 /* a code's length in bits */
    unsigned sym;                 /* index of code symbols */
    unsigned min, max;            /* minimum and maximum code lengths */
    unsigned root;                /* number of index bits for root table */
    unsigned curr;                /* number of index bits for current table */
    unsigned drop;                /* code bits to drop for sub-table */
    int left;                     /* number of prefix codes available */
    unsigned used;                /* code entries in table used */
    unsigned filled;              /* root entries built so far, a power of two */
    uint16_t rhuff;               /* Reversed huffman code */
    unsigned huff;                /* Huffman code */
    unsigned incr;                /* for incrementing code, index */
    unsigned fill;                /* index for replicating entries */
    unsigned low;                 /* low bits for current root entry */
    unsigned mask;                /* mask for low root bits */
    code here;                    /* table entry for duplication */
    code *next;                   /* next available space in table */
    const uint16_t *base = NULL;  /* base value table to use */
    const uint16_t *extra = NULL; /* extra bits table to use */
    unsigned match = 0;           /* use base and extra for symbol >= match */
    uint16_t ALIGNED_(16) count[MAX_BITS+1]; /* number of codes of each length */
    uint16_t offs[MAX_BITS+1];    /* offsets in table for each length */

    /*
       Process a set of code lengths to create a canonical Huffman code.  The
       code lengths are lens[0..codes-1].  Each length corresponds to the
       symbols 0..codes-1.  The Huffman code is generated by first sorting the
       symbols by length from short to long, and retaining the symbol order
       for codes with equal lengths.  Then the code starts with all zero bits
       for the first code of the shortest length, and the codes are integer
       increments for the same length, and zeros are appended as the length
       increases.  For the deflate format, these bits are stored backwards
       from their more natural integer increment ordering, and so when the
       decoding tables are built in the large loop below, the integer codes
       are incremented backwards.

       This routine assumes, but does not check, that all of the entries in
       lens[] are in the range 0..MAXBITS.  The caller must assure this.
       1..MAXBITS is interpreted as that code length.  zero means that that
       symbol does not occur in this code.

       The codes are sorted by computing a count of codes for each length,
       creating from that a table of starting indices for each length in the
       sorted table, and then entering the symbols in order in the sorted
       table.  The sorted table is work[], with that space being provided by
       the caller.

       The length counts are used for other purposes as well, i.e. finding
       the minimum and maximum length codes, determining if there are any
       codes at all, checking for a valid set of lengths, and looking ahead
       at length counts to determine sub-table sizes when building the
       decoding tables.
     */

    /* accumulate lengths for codes (assumes lens[] all in 0..MAXBITS) */
    count_lengths(lens, codes, count);

    /* bound code lengths, force root to be within code lengths */
    root = *bits;
    for (max = MAX_BITS; max >= 1; max--)
        if (count[max] != 0) break;
    root = MIN(root, max);
    if (UNLIKELY(max == 0)) {           /* no symbols to code at all */
        here.op = (unsigned char)64;    /* invalid code marker */
        here.bits = (unsigned char)1;
        here.val = (uint16_t)0;
        *(*table)++ = here;             /* make a table to force an error */
        *(*table)++ = here;
        *bits = 1;
        return 0;     /* no symbols, but wait for decoding to report error */
    }
    for (min = 1; min < max; min++)
        if (count[min] != 0) break;
    root = MAX(root, min);

    /* Growing root doubles the table build and its footprint, a cost paid once per block, but it
       only pays off on the symbols that exceed the smaller root. Weighting count[] by the code
       space each length occupies estimates how often that happens, without decoding the block. */
    if (type == LENS && root == MAX_LEN_ROOT_BITS) {
        unsigned space = 0;
        for (len = root; len <= MAX_BITS; len++)
            space += (unsigned)count[len] << (MAX_BITS - len);
        if (space < ROOT_GROW_MIN_SPACE)
            root--;
    }

    /* check for an over-subscribed or incomplete set of lengths */
    left = 1;
    for (len = 1; len <= MAX_BITS; len++) {
        left <<= 1;
        left -= count[len];
        if (left < 0) return -1;        /* over-subscribed */
    }
    if (left > 0 && (type == CODES || max != 1))
        return -1;                      /* incomplete set */

    /* generate offsets into symbol table for each length for sorting */
    offs[1] = 0;
    for (len = 1; len < MAX_BITS; len++)
        offs[len + 1] = offs[len] + count[len];

    /* sort symbols by length, by symbol order within each length */
    for (sym = 0; sym < codes; sym++)
        if (lens[sym] != 0) work[offs[lens[sym]]++] = (uint16_t)sym;

    /*
       Create and fill in decoding tables.  In this loop, the table being
       filled is at next and has curr index bits.  The code being used is huff
       with length len.  That code is converted to an index by dropping drop
       bits off of the bottom.  For codes where len is less than drop + curr,
       those top drop + curr - len bits are incremented through all values to
       fill the table with replicated entries.

       root is the number of index bits for the root table.  When len exceeds
       root, sub-tables are created pointed to by the root entry with an index
       of the low root bits of huff.  This is saved in low to check for when a
       new sub-table should be started.  drop is zero when the root table is
       being filled, and drop is root when sub-tables are being filled.

       When a new sub-table is needed, it is necessary to look ahead in the
       code lengths to determine what size sub-table is needed.  The length
       counts are used for this, and so count[] is decremented as codes are
       entered in the tables.

       used keeps track of how many table entries have been allocated from the
       provided *table space.  It is checked for LENS and DIST tables against
       the constants ENOUGH_LENS and ENOUGH_DISTS to guard against changes in
       the initial root table size constants.  See the comments in inftrees.h
       for more information.

       sym increments through all symbols, and the loop terminates when
       all codes of length max, i.e. all codes, have been processed.  This
       routine permits incomplete codes, so another loop after this one fills
       in the rest of the decoding tables with invalid code markers.
     */

    /* The packed table fill below reads and writes each entry as a single uint32_t. */
    Assert(sizeof(code) == 4, "code entry must be exactly 4 bytes");

    /* set up for code type */
    switch (type) {
    case CODES:
        base = extra = work;    /* dummy value--not used */
        match = 20;
        break;
    case LENS:
        base = lbase;
        extra = lext;
        match = 257;
        break;
    case DISTS:
        base = dbase;
        extra = dext;
    }

    /* initialize state for loop */
    rhuff = 0;                  /* starting code, reversed */
    huff = 0;                   /* starting code */
    sym = 0;                    /* starting code symbol */
    len = min;                  /* starting code length */
    next = *table;              /* current table to fill in */
    curr = root;                /* current table index bits */
    drop = 0;                   /* current bits to drop from code for index */
    low = (unsigned)(-1);       /* trigger new sub-table when len > root */
    used = 1U << root;          /* use root table entries */
    filled = 1;                 /* root entries are written once and repeated by doubling */
    mask = used - 1;            /* mask for comparing low */

    /* check available table space */
    if ((type == LENS && used > ENOUGH_LENS) ||
        (type == DISTS && used > ENOUGH_DISTS))
        return 1;

    /* Codes of up to root bits go in the root table once each, and copying the table so far to its upper
       half repeats every shorter entry */
    while (len <= root) {
        here.bits = (unsigned char)(len - drop);
        if (LIKELY(work[sym] >= match)) {
            unsigned op = extra[work[sym] - match];
            here.op = COMBINE_OP(op, here.bits);
            here.bits = COMBINE_BITS(here.bits, op);
            here.val = base[work[sym] - match];
        } else if (work[sym] + 1U < match) {
            here.op = (unsigned char)0;
            here.val = work[sym];
        } else {
            here.op = (unsigned char)(32 + 64);         /* end of block */
            here.val = 0;
        }
        while (filled < 1U << len) {
            memcpy(next + filled, next, filled * sizeof(code));
            filled <<= 1;
        }
        next[huff] = here;
        revs[sym] = (uint16_t)huff;

        /* backwards increment the len-bit code huff */
        rhuff = (uint16_t)(rhuff + (0x8000u >> (len - 1)));
        huff = zng_bitreverse16(rhuff);

        sym++;
        if (--(count[len]) == 0) {
            if (len == max)
                goto codes_done;
            len = lens[work[sym]];
        }
    }

    /* Longer codes go in sub-tables */
    for (;;) {
        if ((huff & mask) != low) {
            /* if first time, finish the root table and transition to sub-tables */
            if (drop == 0) {
                for (; filled < used; filled <<= 1)
                    memcpy(next + filled, next, filled * sizeof(code));
                drop = root;
            }

            /* increment past last table */
            next += 1U << curr;

            /* determine length of next table */
            curr = len - drop;
            left = (int)(1 << curr);
            while (curr + drop < max) {
                left -= count[curr + drop];
                if (left <= 0)
                    break;
                curr++;
                left <<= 1;
            }

            /* check for enough space */
            used += 1U << curr;
            if ((type == LENS && used > ENOUGH_LENS) || (type == DISTS && used > ENOUGH_DISTS))
                return 1;

            /* point entry in root table to sub-table */
            low = huff & mask;
            (*table)[low].op = (unsigned char)curr;
            (*table)[low].bits = (unsigned char)root;
            (*table)[low].val = (uint16_t)(next - *table);
        }

        here.bits = (unsigned char)(len - drop);
        if (LIKELY(work[sym] >= match)) {
            unsigned op = extra[work[sym] - match];
            here.op = COMBINE_OP(op, here.bits);
            here.bits = COMBINE_BITS(here.bits, op);
            here.val = base[work[sym] - match];
        } else if (work[sym] + 1U < match) {
            here.op = (unsigned char)0;
            here.val = work[sym];
        } else {
            here.op = (unsigned char)(32 + 64);         /* end of block */
            here.val = 0;
        }

        revs[sym] = (uint16_t)huff;

        /* replicate for those indices with low len bits equal to huff */
        incr = 1U << (len - drop);
        fill = 1U << curr;
        {
            /* `here` is a 4-byte struct that the compiler writes one field at a time.
               Read it as a packed uint32_t so each slot is filled by a single store. */
            uint32_t here_u32 = zng_memread_4(&here);
            code *base_ptr = next + (huff >> drop);
            unsigned step4 = incr << 2;
            /* Unroll by four so the slot addresses are independent. */
            while (fill >= step4) {
                zng_memwrite_4(&base_ptr[fill - 1 * incr], here_u32);
                zng_memwrite_4(&base_ptr[fill - 2 * incr], here_u32);
                zng_memwrite_4(&base_ptr[fill - 3 * incr], here_u32);
                zng_memwrite_4(&base_ptr[fill - 4 * incr], here_u32);
                fill -= step4;
            }
            while (fill != 0) {
                fill -= incr;
                zng_memwrite_4(&base_ptr[fill], here_u32);
            }
        }

        /* backwards increment the len-bit code huff */
        rhuff = (uint16_t)(rhuff + (0x8000u >> (len - 1)));
        huff = zng_bitreverse16(rhuff);

        /* go to next symbol, update count, len */
        sym++;
        if (--(count[len]) == 0) {
            if (len == max)
                break;
            len = lens[work[sym]];
        }
    }

codes_done:
    if (drop == 0) {
        for (; filled < 1U << root; filled <<= 1)
            memcpy(next + filled, next, filled * sizeof(code));
    }

    /* fill in remaining table entry if code is incomplete (guaranteed to have
       at most one remaining entry, since if the code is incomplete, the
       maximum code length that was allowed to get this far is one bit) */
    if (UNLIKELY(huff != 0)) {
        here.op = (unsigned char)64;            /* invalid code marker */
        here.bits = (unsigned char)(len - drop);
        here.val = (uint16_t)0;
        next[huff] = here;
    }

    /* set return parameters */
    *table += used;
    *bits = root;
    return 0;
}

/* Where each whole_code field sits in a uint64_t that is stored as the entry's eight bytes */
#if BYTE_ORDER == BIG_ENDIAN
#  define WHOLE_AT(little, big) (big)
#else
#  define WHOLE_AT(little, big) (little)
#endif
#define WHOLE_HERE   WHOLE_AT(0, 32)
#define WHOLE_LIT1   WHOLE_AT(0, 56)    /* first literal, stored first by the 2-byte write */
#define WHOLE_LIT2   WHOLE_AT(8, 48)
#define WHOLE_LOW    WHOLE_AT(0, 48)
#define WHOLE_BASE   WHOLE_AT(16, 32)
#define WHOLE_BEFORE WHOLE_AT(32, 24)
#define WHOLE_TOTAL  WHOLE_AT(40, 16)
#define WHOLE_COUNT  WHOLE_AT(48, 8)
#define WHOLE_ADV    WHOLE_AT(56, 0)

static inline uint64_t whole_split(const code *here) {
    return (uint64_t)zng_memread_4(here) << WHOLE_HERE | (uint64_t)WHOLE_SPLIT << WHOLE_TOTAL;
}

typedef struct {
    uint16_t at;        /* index bits of the length code and its extra bits */
    uint8_t bits;
    uint8_t length;
    uint64_t add;       /* the length's part of the entry */
} whole_run;

typedef struct {
    uint16_t at;        /* reversed distance code */
    uint16_t most;      /* longest match the distance allows */
    uint64_t part;      /* the distance's part of the entry */
} whole_dist;

/*
   Build the entries of whole from the code lengths in lens[0..nlen-1] and lens[nlen..nlen+ndist-1],
   and lencode, whose root has lenbits index bits. Each index gets one or two literals when their
   codes fit in WHOLE_BITS, a match of up to WHOLE_LONGEST bytes when its length code, length extra
   bits and distance code fit and every distance of the distance code is at least the length, and
   WHOLE_SPLIT otherwise.

   Entries go in by the bits they take. Before those of len bits, the table so far is copied to its
   upper half, which repeats every shorter entry for the bits that follow it.
 */
static inline void whole_put(whole_code *Z_RESTRICT entries, uint8_t *Z_RESTRICT totals, unsigned at, uint64_t entry,
                             unsigned total) {
    zng_memwrite_8(&entries[at], entry);
    totals[at] = (uint8_t)(total >= WHOLE_SPLIT ? WHOLE_SPLIT_FLAG : total);
}

void Z_INTERNAL zng_inflate_whole(whole_table *whole, const uint16_t *lens, unsigned nlen, unsigned ndist,
                                  const code *lcode, unsigned lenbits, const uint16_t *sorted, const uint16_t *revs) {
    uint16_t ALIGNED_(16) count[MAX_BITS + 1];
    uint16_t ALIGNED_(16) lits[MAX_BITS + 1];
    uint16_t at[MAX_BITS + 2], onext[MAX_BITS + 1];
    uint16_t oth_at[MAX_BITS + 2], run_at[MAX_BITS + 2], dist_at[MAX_BITS + 2];
    uint16_t oth_to[MAX_BITS + 2], run_to[MAX_BITS + 2], dist_to[MAX_BITS + 2];
    uint16_t oth[32];                   /* reversed codes of the other symbols, by code length */
    uint64_t oth_entry[32];             /* their entries */
    whole_run runs[WHOLE_LONGEST], found[WHOLE_LONGEST];
    whole_dist dists[30];
    const uint16_t *dlens = lens + nlen;
    whole_code *Z_RESTRICT entries = whole->entry;
    uint8_t *Z_RESTRICT totals = whole->total;
    unsigned size = 1U << WHOLE_BITS, lmask = (1U << lenbits) - 1, sym, len, left = 1, nrun = 0, i, j;

    count_lengths((uint16_t *)lens, 256, lits);
    count_lengths((uint16_t *)lens + 256, (int)nlen - 256, count);
    for (len = 0; len <= MAX_BITS; len++)
        count[len] += lits[len];
    count[0] = 0;
    at[1] = 0;
    for (len = 1; len <= MAX_BITS; len++) {
        left = (left << 1) - count[len];
        at[len + 1] = (uint16_t)(at[len] + count[len]);
        onext[len] = (uint16_t)(at[len] + lits[len]);
    }
    if (left != 0) {                    /* incomplete code: some indexes have no symbol */
        for (i = 0; i < size; i++)
            whole_put(entries, totals, i, whole_split(&lcode[i & lmask]), WHOLE_SPLIT);
    }

    oth_at[1] = 0;
    for (len = 1; len <= MAX_BITS; len++)
        oth_at[len + 1] = (uint16_t)(oth_at[len] + (len <= WHOLE_BITS ? count[len] - lits[len] : 0));
    memcpy(oth_to, oth_at, sizeof(oth_to));
    memset(run_at, 0, sizeof(run_at));
    /* In sorted, each code length's literals come first, so the other symbols of a length follow them in
       symbol order, which keeps the runs below in order of length */
    for (sym = 256; sym < nlen; sym++) {
        len = lens[sym];
        if (len == 0 || len > WHOLE_BITS)
            continue;
        unsigned rev = revs[onext[len]++];
        oth[oth_to[len]] = (uint16_t)rev;
        if (sym < 257 || sym > 285) {
            oth_entry[oth_to[len]++] = whole_split(&lcode[rev & lmask]);
            continue;
        }
        unsigned extra = lext[sym - 257] & 15, bits = len + extra, base = lbase[sym - 257];
        oth_entry[oth_to[len]++] = (uint64_t)((1U << extra) - 1) << WHOLE_LOW | (uint64_t)base << WHOLE_BASE |
                                   (uint64_t)len << WHOLE_BEFORE | (uint64_t)(WHOLE_SPLIT + bits) << WHOLE_TOTAL;
        if (base <= WHOLE_LONGEST) {
            for (unsigned lk = 0; lk < 1U << extra && base + lk <= WHOLE_LONGEST && bits < WHOLE_BITS; lk++) {
                found[nrun].at = (uint16_t)(rev | lk << len);
                found[nrun].bits = (uint8_t)bits;
                found[nrun].length = (uint8_t)(base + lk);
                found[nrun++].add = (uint64_t)bits << WHOLE_BEFORE | (uint64_t)bits << WHOLE_TOTAL |
                                    (uint64_t)(base + lk) << WHOLE_ADV;
                run_at[bits + 1]++;
            }
        }
    }
    for (len = 1; len <= MAX_BITS; len++)
        run_at[len + 1] = (uint16_t)(run_at[len + 1] + run_at[len]);
    memcpy(run_to, run_at, sizeof(run_to));
    for (i = 0; i < nrun; i++)
        runs[run_to[found[i].bits]++] = found[i];

    {
        uint16_t dcount[MAX_BITS + 1] = {0}, dnext[MAX_BITS + 1], dfit[MAX_BITS + 1] = {0};
        for (i = 0; i < ndist; i++) {
            dcount[dlens[i]]++;
            if (i < 30 && dlens[i] < WHOLE_BITS)
                dfit[dlens[i]]++;
        }
        dcount[0] = dfit[0] = 0;
        dnext[1] = 0;
        dist_at[1] = 0;
        for (len = 1; len <= MAX_BITS; len++) {
            if (len < MAX_BITS)
                dnext[len + 1] = (uint16_t)((dnext[len] + dcount[len]) << 1);
            dist_at[len + 1] = (uint16_t)(dist_at[len] + dfit[len]);
        }
        memcpy(dist_to, dist_at, sizeof(dist_to));
        for (i = 0; i < ndist; i++) {
            len = dlens[i];
            if (len == 0)
                continue;
            unsigned rev = zng_bitreverse16(dnext[len]++) >> (16 - len);
            if (i >= 30 || len >= WHOLE_BITS)
                continue;
            unsigned extra = dext[i] - 16, base = dbase[i];
            whole_dist *d = &dists[dist_to[len]++];
            d->at = (uint16_t)rev;
            d->most = (uint16_t)(base < WHOLE_LONGEST ? base : WHOLE_LONGEST);
            d->part = (uint64_t)(uint16_t)~((1U << extra) - 1) << WHOLE_LOW | (uint64_t)(uint16_t)(0U - base) << WHOLE_BASE |
                      (uint64_t)len << WHOLE_BEFORE | (uint64_t)(len + extra) << WHOLE_TOTAL;
        }
    }

    const uint64_t away = (uint64_t)63 << WHOLE_BEFORE;
    for (len = 1; len <= WHOLE_BITS; len++) {
        unsigned half = 1U << (len - 1);
        if (len > 1) {
            memcpy(entries + half, entries, sizeof(whole_code) * half);
            memcpy(totals + half, totals, half);
        }
        uint64_t one = away | (uint64_t)(uint16_t)(0U - (WHOLE_AWAY - 1)) << WHOLE_BASE | (uint64_t)len << WHOLE_TOTAL |
                       (uint64_t)1 << WHOLE_COUNT | (uint64_t)1 << WHOLE_ADV;
        uint64_t two = away | (uint64_t)(uint16_t)(0U - (WHOLE_AWAY - 2)) << WHOLE_BASE | (uint64_t)len << WHOLE_TOTAL |
                       (uint64_t)2 << WHOLE_COUNT | (uint64_t)2 << WHOLE_ADV;
        for (i = at[len]; i < at[len] + lits[len]; i++)
            whole_put(entries, totals, revs[i], one | (uint64_t)sorted[i] << WHOLE_LIT1, len);
        for (unsigned a = 1; a < len; a++) {
            unsigned b = len - a;
            if (lits[a] == 0)
                continue;
            for (j = at[b]; j < at[b] + lits[b]; j++) {
                uint64_t t = two | (uint64_t)sorted[j] << WHOLE_LIT2;
                unsigned high = (unsigned)revs[j] << a;
                for (i = at[a]; i < at[a] + lits[a]; i++)
                    whole_put(entries, totals, high | revs[i], t | (uint64_t)sorted[i] << WHOLE_LIT1, len);
            }
        }
        for (i = oth_at[len]; i < oth_at[len + 1]; i++)
            whole_put(entries, totals, oth[i], oth_entry[i], (uint8_t)(oth_entry[i] >> WHOLE_TOTAL));
        for (unsigned bits = 1; bits < len; bits++) {
            unsigned dl = len - bits;
            if (run_at[bits] == run_at[bits + 1])
                continue;
            for (j = dist_at[dl]; j < dist_at[dl + 1]; j++) {
                unsigned high = (unsigned)dists[j].at << bits, total = bits + (uint8_t)(dists[j].part >> WHOLE_TOTAL);
                uint64_t part = dists[j].part;
                /* the runs of a length code size go by length, so those the distance allows come first */
                for (i = run_at[bits]; i < run_at[bits + 1] && runs[i].length <= dists[j].most; i++)
                    whole_put(entries, totals, runs[i].at | high, part + runs[i].add, total);
            }
        }
    }

    for (i = at[WHOLE_BITS + 1]; i < at[MAX_BITS + 1]; i++) {   /* longer codes go to lencode's subtables */
        unsigned low = revs[i] & (size - 1);
        whole_put(entries, totals, low, whole_split(&lcode[low & lmask]), WHOLE_SPLIT);
    }
}
