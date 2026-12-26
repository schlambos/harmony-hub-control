/*
 * Protocol building blocks for the Apple TV plugin (com.melodious.appletv).
 *
 * New C written from protocol facts: RFC 5054 (SRP), RFC 8032 (Ed25519 via
 * Monocypher), HomeKit Accessory Protocol TLV8 and session framing as used by
 * AirPlay 2, the binary property list format, RTSP and a generic protobuf
 * wire codec (MRP). No pyatv code.
 *
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef APPLETV_PROTO_H
#define APPLETV_PROTO_H

#include <stddef.h>
#include <stdint.h>

/* ---------------- byte buffer ---------------- */
struct atv_buf {
	unsigned char *data;
	size_t len;
	size_t cap;
	int err;
};
void atv_buf_init(struct atv_buf *b);
void atv_buf_free(struct atv_buf *b);
void atv_buf_reserve(struct atv_buf *b, size_t extra);
void atv_buf_put(struct atv_buf *b, const void *data, size_t len);
void atv_buf_u8(struct atv_buf *b, unsigned v);
void atv_buf_zeros(struct atv_buf *b, size_t n);
int atv_buf_hex(struct atv_buf *b, const char *hex);

/* ---------------- crypto helpers ---------------- */
void atv_sha512(unsigned char out[64], const void *data, size_t len);
void atv_sha512_2(unsigned char out[64], const void *a, size_t alen,
    const void *b, size_t blen);
void atv_hmac_sha512(unsigned char out[64], const void *key, size_t klen,
    const void *data, size_t dlen);
/* HKDF-SHA512, exactly one 32-byte output block (salt/info <= 64 bytes here). */
void atv_hkdf32(unsigned char out[32], const void *salt, size_t salt_len,
    const void *info, size_t info_len, const void *ikm, size_t ikm_len);

/* ChaCha20-Poly1305 (IETF layout) as HAP uses it. nonce is 12 bytes. */
void atv_aead_encrypt(unsigned char *out, unsigned char tag[16],
    const unsigned char key[32], const unsigned char nonce[12],
    const void *aad, size_t aad_len, const void *plain, size_t len);
int atv_aead_decrypt(unsigned char *out,
    const unsigned char key[32], const unsigned char nonce[12],
    const void *aad, size_t aad_len, const void *cipher, size_t len,
    const unsigned char tag[16]);

/* X25519 (BearSSL c25519_i31): multiply a little-endian u coordinate by a
 * 32-byte scalar. Returns 1 on success. */
int atv_x25519(unsigned char out[32], const unsigned char scalar[32],
    const unsigned char point[32]);

/* Ed25519 (Monocypher optional implementation). seed is 32 bytes. */
void atv_ed25519_key_pair(unsigned char secret_key[64], unsigned char public_key[32],
    const unsigned char seed[32]);
void atv_ed25519_expand_seed(unsigned char secret_key[64],
    const unsigned char seed[32], const unsigned char public_key[32]);
void atv_ed25519_sign(unsigned char signature[64],
    const unsigned char secret_key[64], const void *msg, size_t len);
int atv_ed25519_check(const unsigned char signature[64],
    const unsigned char public_key[32], const void *msg, size_t len);

/* ---------------- SRP-6a (RFC 5054) ---------------- */
#define ATV_SRP_NBYTES 384
/* i31 stores a bit-length word; 3072 bits occupies 101 31-bit words plus
 * the bit-length word, and BearSSL rounds temporary areas up to even. */
#define ATV_SRP_I31_WORDS 110
#define ATV_SRP_XBYTES 64
/* a + u*x is below 2^1025 (a, u and x are 512-bit), so its low 129 bytes are
 * the whole exponent. */
#define ATV_SRP_EXP_BYTES 129

/* Where a resumable modular exponentiation is (appletv_srp.c). */
struct atv_srp_mp {
	size_t epos, elen;
	uint32_t acc, bits;
	int acc_len, k, sq, phase;
	unsigned u;
};

struct atv_srp {
	uint32_t N[ATV_SRP_I31_WORDS];
	uint32_t g[ATV_SRP_I31_WORDS];
	uint32_t v[ATV_SRP_I31_WORDS]; /* server verifier (server side) */
	uint32_t b[ATV_SRP_I31_WORDS]; /* our private value (client a) */
	uint32_t B[ATV_SRP_I31_WORDS]; /* peer public value */
	uint32_t S[ATV_SRP_I31_WORDS];
	uint32_t tmp[(ATV_SRP_I31_WORDS + 4) * 16 + 32];
	unsigned char tmpx[ATV_SRP_I31_WORDS * 4 + 16];
	unsigned char private_bytes[64];
	unsigned char salt[64];
	size_t salt_len;
	char username[64];
	unsigned char K[64];
	size_t K_len;
	unsigned char M[64];
	size_t M_len;
	int is_server;
	/* client step state */
	struct atv_srp_mp mp;
	int stage;
	unsigned char exp[ATV_SRP_EXP_BYTES];
	unsigned char xhash[64];
	unsigned char own_A[ATV_SRP_NBYTES];
	unsigned char peer_B[ATV_SRP_NBYTES];
};

/* Resumable client. Each step does at most `budget` 3072-bit Montgomery
 * multiplications (0 = no limit) and returns 1 once the value is ready. */
void atv_srp_client_start_begin(struct atv_srp *s,
    const unsigned char private_value[64]);
int atv_srp_client_start_step(struct atv_srp *s, unsigned budget,
    unsigned char a_public[ATV_SRP_NBYTES]);
void atv_srp_client_finish_begin(struct atv_srp *s,
    const unsigned char a_public[ATV_SRP_NBYTES],
    const unsigned char server_B[ATV_SRP_NBYTES],
    const unsigned char *salt, size_t salt_len,
    const char *username, const char *password,
    const unsigned char private_value[64]);
/* K and M are ready once this returns 1. */
int atv_srp_client_finish_step(struct atv_srp *s, unsigned budget);

/* Client: generate a, compute A. Returns A in out (384 bytes). */
int atv_srp_client_start(struct atv_srp *s, unsigned char a_public[ATV_SRP_NBYTES],
    const unsigned char private_value[64]);
/* Client: with salt, server B and password, compute A, K and proof M.
 * a_public is the value returned by client_start. */
int atv_srp_client_finish(struct atv_srp *s,
    const unsigned char a_public[ATV_SRP_NBYTES],
    const unsigned char server_B[ATV_SRP_NBYTES],
    const unsigned char *salt, size_t salt_len,
    const char *username, const char *password,
    const unsigned char private_value[64]);
/* Client: verify server proof H(A|M|K). */
int atv_srp_client_verify(struct atv_srp *s,
    const unsigned char a_public[ATV_SRP_NBYTES],
    const unsigned char server_proof[64], size_t proof_len);

/* Server side, used by the fake and unit tests. */
int atv_srp_server_start(struct atv_srp *s, unsigned char salt[16],
    const char *username, const char *password,
    unsigned char server_B[ATV_SRP_NBYTES], const unsigned char private_value[64]);
int atv_srp_server_finish(struct atv_srp *s,
    const unsigned char client_A[ATV_SRP_NBYTES],
    const unsigned char client_proof[64], size_t proof_len);
int atv_srp_server_proof(struct atv_srp *s,
    const unsigned char client_A[ATV_SRP_NBYTES], unsigned char out[64]);

/* ---------------- TLV8 ---------------- */
#define ATV_TLV_MAX 24
struct atv_tlv_entry {
	unsigned char tag;
	unsigned char *value;
	size_t len;
	size_t cap;
};
struct atv_tlv {
	struct atv_tlv_entry e[ATV_TLV_MAX];
	size_t n;
};
void atv_tlv_init(struct atv_tlv *t);
void atv_tlv_free(struct atv_tlv *t);
/* Parse; repeated tags are concatenated as HAP requires. Returns 0 on success. */
int atv_tlv_parse(struct atv_tlv *t, const unsigned char *data, size_t len);
const unsigned char *atv_tlv_get(const struct atv_tlv *t, unsigned char tag,
    size_t *len);
void atv_tlv_put(struct atv_buf *b, unsigned char tag, const void *value, size_t len);

/* ---------------- binary plist ---------------- */
struct atv_plist {
	struct atv_buf b;       /* complete file being built */
	struct atv_buf objs;    /* object bodies */
	uint32_t nobj;
	uint32_t top;
};
void atv_plist_init(struct atv_plist *p);
void atv_plist_free(struct atv_plist *p);
uint32_t atv_plist_int(struct atv_plist *p, uint64_t v);
uint32_t atv_plist_bool(struct atv_plist *p, int v);
uint32_t atv_plist_data(struct atv_plist *p, const void *data, size_t len);
uint32_t atv_plist_string(struct atv_plist *p, const char *s);
uint32_t atv_plist_array(struct atv_plist *p, const uint32_t *refs, size_t n);
uint32_t atv_plist_dict(struct atv_plist *p, const uint32_t *key_refs,
    const uint32_t *val_refs, size_t n);
/* Finish with top object. Returns malloc'd bytes in *out (caller frees). */
int atv_plist_finish(struct atv_plist *p, uint32_t top,
    unsigned char **out, size_t *out_len);

struct atv_plist_obj {
	unsigned type;
	uint64_t i;
	const unsigned char *p;
	size_t n;
};
struct atv_plist_view {
	const unsigned char *base;
	const unsigned char *end;
	size_t offset_size;
	size_t ref_size;
	uint64_t nobj;
	uint64_t top;
	const unsigned char *offsets;
};
int atv_plist_open(struct atv_plist_view *v, const unsigned char *data, size_t len);
int atv_plist_obj_at(struct atv_plist_view *v, uint64_t idx,
    struct atv_plist_obj *out);
int atv_plist_dict_get(struct atv_plist_view *v, uint64_t dict_idx,
    const char *key, struct atv_plist_obj *out);
/* Same, but also returns the value object's index (for nested walks). */
int atv_plist_dict_ref(struct atv_plist_view *v, uint64_t dict_idx,
    const char *key, uint64_t *ref_out);
/* Follow /key/key/... (string keys only). */
int atv_plist_path(struct atv_plist_view *v, uint64_t root,
    const char *const *keys, size_t nkeys, struct atv_plist_obj *out);
int atv_plist_array_at(struct atv_plist_view *v, uint64_t arr_idx,
    uint64_t pos, struct atv_plist_obj *out);

/* ---------------- protobuf wire codec ---------------- */
void atv_pb_varint(struct atv_buf *b, uint64_t v);
void atv_pb_tag(struct atv_buf *b, unsigned field, unsigned wire);
void atv_pb_uint(struct atv_buf *b, unsigned field, uint64_t v);
void atv_pb_bool(struct atv_buf *b, unsigned field, int v);
void atv_pb_bytes(struct atv_buf *b, unsigned field, const void *data, size_t len);
void atv_pb_fixed64(struct atv_buf *b, unsigned field, uint64_t v);
void atv_pb_double(struct atv_buf *b, unsigned field, double d);
void atv_pb_fixed32(struct atv_buf *b, unsigned field, uint32_t v);

struct atv_pb_field {
	unsigned num;
	unsigned wire;
	uint64_t v;             /* wire 0 */
	const unsigned char *p; /* wire 2 */
	size_t n;
};
struct atv_pb_scan {
	const unsigned char *p;
	const unsigned char *end;
};
void atv_pb_scan_init(struct atv_pb_scan *s, const void *data, size_t len);
int atv_pb_next(struct atv_pb_scan *s, struct atv_pb_field *f);
/* Find first field with number/wire (wire 0 matches any). Returns 1 if found. */
int atv_pb_find(const void *data, size_t len, unsigned num, unsigned wire,
    struct atv_pb_field *out);
/* Walk nested length-delimited fields by number. Returns final slice. */
int atv_pb_path(const void *data, size_t len, const unsigned *path, size_t path_len,
    struct atv_pb_field *out);

/* MRP ProtocolMessage builder: type + uniqueIdentifier + one extension. */
struct atv_mrp {
	struct atv_buf msg;
	struct atv_buf inner;
	unsigned type;
	unsigned ext;
	char identifier[40];
	int force_empty_ext;
};
void atv_mrp_init(struct atv_mrp *m, unsigned type, const char *identifier);
void atv_mrp_extension(struct atv_mrp *m, unsigned ext);
void atv_mrp_uint(struct atv_mrp *m, unsigned field, uint64_t v);
void atv_mrp_bytes(struct atv_mrp *m, unsigned field, const void *data, size_t len);
/* Append completed message bytes to out (varint prefixed). */
void atv_mrp_append_framed(struct atv_mrp *m, struct atv_buf *out);
/* Append completed message bytes without the varint prefix. */
void atv_mrp_append_raw(struct atv_mrp *m, struct atv_buf *out);

/* ---------------- AirPlay data-channel frame ---------------- */
#define ATV_DF_HEADER 32
void atv_df_frame(struct atv_buf *out, const char type[4], const char command[4],
    uint64_t seq, const void *payload, size_t payload_len);
int atv_df_next(const unsigned char *data, size_t len, size_t *consumed,
    const unsigned char **payload, size_t *payload_len, uint64_t *seq,
    char type[5], char command[5]);

/* ---------------- RTSP/HTTP ---------------- */
struct atv_http_head {
	int status;
	int cseq;
	size_t content_length;
	int has_content_length;
	size_t head_len;
	char server[96];
	char session[96];
};
/* Parse a response head. Returns 1 complete, 0 need more, -1 malformed. */
int atv_http_parse_response(struct atv_http_head *h,
    const unsigned char *data, size_t len);
void atv_http_request(struct atv_buf *b, const char *method, const char *uri,
    int cseq, const char *dacp_id, unsigned long active_remote,
    const char *session, const char *content_type,
    const void *body, size_t body_len);

/* HAP session framing: 2-byte LE block length + ciphertext (tag included). */
struct atv_hap_crypt {
	unsigned char enc_key[32];
	unsigned char dec_key[32];
	uint64_t enc_seq;
	uint64_t dec_seq;
	int enabled;
};
void atv_hap_set_keys(struct atv_hap_crypt *c,
    const unsigned char out_key[32], const unsigned char in_key[32]);
int atv_hap_encrypt(struct atv_hap_crypt *c, struct atv_buf *out,
    const void *plain, size_t len);
/* Returns plaintext length appended to *plain_out, 0 incomplete, -1 error. */
int atv_hap_decrypt(struct atv_hap_crypt *c, struct atv_buf *in,
    struct atv_buf *plain_out);

/* Random bytes from the worker's seeded PRNG. */
void atv_random(void *out, size_t len);
void atv_random_seed(const unsigned char seed[32]);

#endif
