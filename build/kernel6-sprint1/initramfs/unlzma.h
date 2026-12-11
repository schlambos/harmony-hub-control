/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Bounded standalone LZMA1 decoder for U-Boot uImage payloads (13-byte
 * .lzma header: 1-byte props, 4-byte LE dict size, 8-byte LE uncompressed
 * size, followed by a raw LZMA1 range-coder stream).
 *
 * Follows patches/0005-squashfs-legacy-lzma.patch and Linux
 * lib/decompress_unlzma.c (Alain Knaff, Aurelien Jacobs; based on
 * LzmaDecode.c from LZMA SDK 4.22, Igor Pavlov). Every input read, output
 * write and match distance is bounds-checked.
 */
#ifndef K6_UNLZMA_H
#define K6_UNLZMA_H

#include <stdint.h>
#include <stddef.h>

#define UNLZMA_HDR_SIZE			13
#define UNLZMA_LC_LP_MAX		4

#define UNLZMA_RC_TOP			(1U << 24)
#define UNLZMA_RC_MOVE_BITS		5
#define UNLZMA_RC_MODEL_TOTAL_BITS	11

#define UNLZMA_LIT_SIZE			0x300
#define UNLZMA_NUM_POS_BITS_MAX		4
#define UNLZMA_LEN_NUM_LOW_BITS		3
#define UNLZMA_LEN_NUM_MID_BITS		3
#define UNLZMA_LEN_NUM_HIGH_BITS	8
#define UNLZMA_LEN_CHOICE		0
#define UNLZMA_LEN_CHOICE_2		(UNLZMA_LEN_CHOICE + 1)
#define UNLZMA_LEN_LOW			(UNLZMA_LEN_CHOICE_2 + 1)
#define UNLZMA_LEN_MID			(UNLZMA_LEN_LOW \
		+ (1 << (UNLZMA_NUM_POS_BITS_MAX + UNLZMA_LEN_NUM_LOW_BITS)))
#define UNLZMA_LEN_HIGH			(UNLZMA_LEN_MID \
		+ (1 << (UNLZMA_NUM_POS_BITS_MAX + UNLZMA_LEN_NUM_MID_BITS)))
#define UNLZMA_NUM_LEN_PROBS		(UNLZMA_LEN_HIGH + (1 << UNLZMA_LEN_NUM_HIGH_BITS))
#define UNLZMA_NUM_STATES		12
#define UNLZMA_NUM_LIT_STATES		7
#define UNLZMA_START_POS_MODEL_INDEX	4
#define UNLZMA_END_POS_MODEL_INDEX	14
#define UNLZMA_NUM_FULL_DISTANCES	(1 << (UNLZMA_END_POS_MODEL_INDEX >> 1))
#define UNLZMA_NUM_POS_SLOT_BITS	6
#define UNLZMA_NUM_LEN_TO_POS_STATES	4
#define UNLZMA_NUM_ALIGN_BITS		4
#define UNLZMA_MATCH_MIN_LEN		2

#define UNLZMA_IS_MATCH			0
#define UNLZMA_IS_REP			(UNLZMA_IS_MATCH + (UNLZMA_NUM_STATES << UNLZMA_NUM_POS_BITS_MAX))
#define UNLZMA_IS_REP_G0		(UNLZMA_IS_REP + UNLZMA_NUM_STATES)
#define UNLZMA_IS_REP_G1		(UNLZMA_IS_REP_G0 + UNLZMA_NUM_STATES)
#define UNLZMA_IS_REP_G2		(UNLZMA_IS_REP_G1 + UNLZMA_NUM_STATES)
#define UNLZMA_IS_REP_0_LONG		(UNLZMA_IS_REP_G2 + UNLZMA_NUM_STATES)
#define UNLZMA_POS_SLOT			(UNLZMA_IS_REP_0_LONG \
		+ (UNLZMA_NUM_STATES << UNLZMA_NUM_POS_BITS_MAX))
#define UNLZMA_SPEC_POS			(UNLZMA_POS_SLOT \
		+ (UNLZMA_NUM_LEN_TO_POS_STATES << UNLZMA_NUM_POS_SLOT_BITS))
#define UNLZMA_ALIGN			(UNLZMA_SPEC_POS \
		+ UNLZMA_NUM_FULL_DISTANCES - UNLZMA_END_POS_MODEL_INDEX)
#define UNLZMA_LEN_CODER		(UNLZMA_ALIGN + (1 << UNLZMA_NUM_ALIGN_BITS))
#define UNLZMA_REP_LEN_CODER		(UNLZMA_LEN_CODER + UNLZMA_NUM_LEN_PROBS)
#define UNLZMA_LITERAL			(UNLZMA_REP_LEN_CODER + UNLZMA_NUM_LEN_PROBS)
#define UNLZMA_MAX_PROBS		(UNLZMA_LITERAL + (UNLZMA_LIT_SIZE << UNLZMA_LC_LP_MAX))

struct unlzma_rc {
	const uint8_t *ptr;
	const uint8_t *end;
	uint32_t code;
	uint32_t range;
	int overrun;
};

static inline void unlzma_rc_norm(struct unlzma_rc *rc)
{
	if (rc->range < UNLZMA_RC_TOP) {
		rc->range <<= 8;
		if (rc->ptr < rc->end) {
			rc->code = (rc->code << 8) | *rc->ptr++;
		} else {
			rc->code <<= 8;
			rc->overrun = 1;
		}
	}
}

static inline int unlzma_rc_bit(struct unlzma_rc *rc, uint16_t *p)
{
	uint32_t bound;

	unlzma_rc_norm(rc);
	bound = *p * (rc->range >> UNLZMA_RC_MODEL_TOTAL_BITS);
	if (rc->code < bound) {
		rc->range = bound;
		*p += ((1 << UNLZMA_RC_MODEL_TOTAL_BITS) - *p) >> UNLZMA_RC_MOVE_BITS;
		return 0;
	}
	rc->range -= bound;
	rc->code -= bound;
	*p -= *p >> UNLZMA_RC_MOVE_BITS;
	return 1;
}

static inline int unlzma_rc_direct_bit(struct unlzma_rc *rc)
{
	unlzma_rc_norm(rc);
	rc->range >>= 1;
	if (rc->code >= rc->range) {
		rc->code -= rc->range;
		return 1;
	}
	return 0;
}

static inline uint32_t unlzma_rc_bittree(struct unlzma_rc *rc, uint16_t *p, int num_bits)
{
	uint32_t sym = 1;
	int i;

	for (i = 0; i < num_bits; i++)
		sym = (sym << 1) | unlzma_rc_bit(rc, p + sym);
	return sym - (1U << num_bits);
}

static inline uint32_t unlzma_rc_bittree_rev(struct unlzma_rc *rc, uint16_t *p, int num_bits)
{
	uint32_t sym = 1, res = 0;
	int i;

	for (i = 0; i < num_bits; i++) {
		int bit = unlzma_rc_bit(rc, p + sym);

		sym = (sym << 1) | bit;
		res |= (uint32_t)bit << i;
	}
	return res;
}

static uint32_t unlzma_len(struct unlzma_rc *rc, uint16_t *p, uint32_t pos_state)
{
	if (!unlzma_rc_bit(rc, p + UNLZMA_LEN_CHOICE))
		return unlzma_rc_bittree(rc, p + UNLZMA_LEN_LOW +
					 (pos_state << UNLZMA_LEN_NUM_LOW_BITS),
					 UNLZMA_LEN_NUM_LOW_BITS);
	if (!unlzma_rc_bit(rc, p + UNLZMA_LEN_CHOICE_2))
		return (1U << UNLZMA_LEN_NUM_LOW_BITS) +
			unlzma_rc_bittree(rc, p + UNLZMA_LEN_MID +
					  (pos_state << UNLZMA_LEN_NUM_MID_BITS),
					  UNLZMA_LEN_NUM_MID_BITS);
	return (1U << UNLZMA_LEN_NUM_LOW_BITS) + (1U << UNLZMA_LEN_NUM_MID_BITS) +
		unlzma_rc_bittree(rc, p + UNLZMA_LEN_HIGH, UNLZMA_LEN_NUM_HIGH_BITS);
}

static int unlzma_header_size(const uint8_t *in, size_t in_len, uint64_t *out_size)
{
	uint32_t lo, hi;

	if (in_len < UNLZMA_HDR_SIZE + 5)
		return -1;
	if (in[0] >= 9 * 5 * 5)
		return -1;
	lo = (uint32_t)in[5] | ((uint32_t)in[6] << 8) |
	     ((uint32_t)in[7] << 16) | ((uint32_t)in[8] << 24);
	hi = (uint32_t)in[9] | ((uint32_t)in[10] << 8) |
	     ((uint32_t)in[11] << 16) | ((uint32_t)in[12] << 24);
	*out_size = ((uint64_t)hi << 32) | lo;
	return 0;
}

/*
 * Decode a standalone LZMA1 stream (13-byte header + payload) into `out`
 * (capacity `out_max`). Returns decoded length in `*out_len`, or -1 on any
 * framing, bounds, or stream corruption error.
 */
static int unlzma_decode(const uint8_t *in, size_t in_len, uint8_t *out,
			 size_t out_max, size_t *out_len)
{
	static uint16_t probs[UNLZMA_MAX_PROBS];
	struct unlzma_rc rc;
	uint64_t hdr_size = 0;
	uint32_t lc, lp, pb, pos_state_mask, lit_pos_mask;
	uint32_t rep0 = 1, rep1 = 1, rep2 = 1, rep3 = 1;
	uint32_t state = 0, num_probs, i;
	size_t pos = 0, limit;
	uint8_t props, prev = 0;
	int known_size;

	if (unlzma_header_size(in, in_len, &hdr_size) < 0)
		return -1;
	known_size = (hdr_size != ~0ULL);
	if (known_size) {
		if (hdr_size == 0 || hdr_size > out_max)
			return -1;
		limit = (size_t)hdr_size;
	} else {
		limit = out_max;
	}

	props = in[0];
	lc = props % 9;
	lp = (props / 9) % 5;
	pb = props / 45;
	if (lc + lp > UNLZMA_LC_LP_MAX)
		return -1;
	pos_state_mask = (1U << pb) - 1;
	lit_pos_mask = (1U << lp) - 1;

	num_probs = UNLZMA_LITERAL + (UNLZMA_LIT_SIZE << (lc + lp));
	for (i = 0; i < num_probs; i++)
		probs[i] = (1 << UNLZMA_RC_MODEL_TOTAL_BITS) >> 1;

	rc.ptr = in + UNLZMA_HDR_SIZE;
	rc.end = in + in_len;
	rc.code = 0;
	rc.range = 0xFFFFFFFFU;
	rc.overrun = 0;
	for (i = 0; i < 5; i++)
		rc.code = (rc.code << 8) | *rc.ptr++;

	while (!known_size || pos < limit) {
		uint32_t pos_state = (uint32_t)pos & pos_state_mask, len;

		if (rc.overrun)
			return -1;

		if (!unlzma_rc_bit(&rc, probs + UNLZMA_IS_MATCH +
				   (state << UNLZMA_NUM_POS_BITS_MAX) + pos_state)) {
			uint16_t *lit = probs + UNLZMA_LITERAL + UNLZMA_LIT_SIZE *
				((((uint32_t)pos & lit_pos_mask) << lc) + (prev >> (8 - lc)));
			uint32_t sym = 1;

			if (pos >= limit)
				return -1;
			if (state >= UNLZMA_NUM_LIT_STATES) {
				uint32_t match_byte;

				if (rep0 > pos)
					return -1;
				match_byte = out[pos - rep0];
				do {
					uint32_t match_bit = (match_byte >> 7) & 1;
					uint32_t bit;

					match_byte <<= 1;
					bit = unlzma_rc_bit(&rc, lit + ((1 + match_bit) << 8) + sym);
					sym = (sym << 1) | bit;
					if (bit != match_bit)
						break;
				} while (sym < 0x100);
			}
			while (sym < 0x100)
				sym = (sym << 1) | unlzma_rc_bit(&rc, lit + sym);
			prev = out[pos++] = (uint8_t)sym;
			state = state < 4 ? 0 : (state < 10 ? state - 3 : state - 6);
			continue;
		}

		if (!unlzma_rc_bit(&rc, probs + UNLZMA_IS_REP + state)) {
			uint32_t slot, len_state;

			rep3 = rep2;
			rep2 = rep1;
			rep1 = rep0;
			len = unlzma_len(&rc, probs + UNLZMA_LEN_CODER, pos_state);
			state = state < UNLZMA_NUM_LIT_STATES ? 7 : 10;
			len_state = len < UNLZMA_NUM_LEN_TO_POS_STATES - 1 ?
				    len : UNLZMA_NUM_LEN_TO_POS_STATES - 1;
			slot = unlzma_rc_bittree(&rc, probs + UNLZMA_POS_SLOT +
						 (len_state << UNLZMA_NUM_POS_SLOT_BITS),
						 UNLZMA_NUM_POS_SLOT_BITS);
			if (slot < UNLZMA_START_POS_MODEL_INDEX) {
				rep0 = slot;
			} else {
				uint32_t num_bits = (slot >> 1) - 1;

				rep0 = (2U | (slot & 1U)) << num_bits;
				if (slot < UNLZMA_END_POS_MODEL_INDEX) {
					rep0 += unlzma_rc_bittree_rev(&rc,
						probs + UNLZMA_SPEC_POS + rep0 - slot - 1,
						num_bits);
				} else {
					uint32_t direct = 0;

					for (i = 0; i < num_bits - UNLZMA_NUM_ALIGN_BITS; i++)
						direct = (direct << 1) | unlzma_rc_direct_bit(&rc);
					rep0 += direct << UNLZMA_NUM_ALIGN_BITS;
					rep0 += unlzma_rc_bittree_rev(&rc, probs + UNLZMA_ALIGN,
								      UNLZMA_NUM_ALIGN_BITS);
				}
			}
			if (++rep0 == 0)
				break;
		} else if (!unlzma_rc_bit(&rc, probs + UNLZMA_IS_REP_G0 + state)) {
			if (!unlzma_rc_bit(&rc, probs + UNLZMA_IS_REP_0_LONG +
					   (state << UNLZMA_NUM_POS_BITS_MAX) + pos_state)) {
				if (rep0 > pos || pos >= limit)
					return -1;
				state = state < UNLZMA_NUM_LIT_STATES ? 9 : 11;
				prev = out[pos] = out[pos - rep0];
				pos++;
				continue;
			}
			len = unlzma_len(&rc, probs + UNLZMA_REP_LEN_CODER, pos_state);
			state = state < UNLZMA_NUM_LIT_STATES ? 8 : 11;
		} else {
			uint32_t dist;

			if (!unlzma_rc_bit(&rc, probs + UNLZMA_IS_REP_G1 + state)) {
				dist = rep1;
			} else {
				if (!unlzma_rc_bit(&rc, probs + UNLZMA_IS_REP_G2 + state)) {
					dist = rep2;
				} else {
					dist = rep3;
					rep3 = rep2;
				}
				rep2 = rep1;
			}
			rep1 = rep0;
			rep0 = dist;
			len = unlzma_len(&rc, probs + UNLZMA_REP_LEN_CODER, pos_state);
			state = state < UNLZMA_NUM_LIT_STATES ? 8 : 11;
		}

		len += UNLZMA_MATCH_MIN_LEN;
		if (rep0 > pos || len > limit - pos)
			return -1;
		do {
			out[pos] = out[pos - rep0];
			pos++;
		} while (--len);
		prev = out[pos - 1];
	}

	if (rc.overrun)
		return -1;
	if (known_size && pos != limit)
		return -1;
	*out_len = pos;
	return 0;
}

#endif
