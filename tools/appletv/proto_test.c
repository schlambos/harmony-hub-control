/* Host unit tests for the Apple TV protocol building blocks. Build with the
 * plugin recipe's BearSSL sources, then run; prints PASS/FAIL lines. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "appletv/appletv_proto.h"
#include "bearssl.h"
#include "inner.h"

static int fails;
static void ok(const char *name, int cond) {
	printf("%s %s\n", cond ? "PASS" : "FAIL", name);
	if (!cond) fails++;
}
static int hexeq(const unsigned char *got, size_t n, const char *hex) {
	size_t i;
	if (strlen(hex) != 2 * n) return 0;
	for (i = 0; i < n; i++) {
		int c1 = hex[2*i], c2 = hex[2*i+1];
		int hi = c1 >= '0' && c1 <= '9' ? c1-'0' : (c1 | 0x20) - 'a' + 10;
		int lo = c2 >= '0' && c2 <= '9' ? c2-'0' : (c2 | 0x20) - 'a' + 10;
		if (got[i] != (unsigned char)((hi << 4) | lo)) return 0;
	}
	return 1;
}
static int hex2bin(const char *hex, unsigned char *out, size_t cap) {
	size_t n = strlen(hex), i;
	if (n / 2 > cap) return -1;
	for (i = 0; i < n; i += 2) {
		int c1 = hex[i], c2 = hex[i+1];
		int hi = c1 >= '0' && c1 <= '9' ? c1-'0' : (c1 | 0x20) - 'a' + 10;
		int lo = c2 >= '0' && c2 <= '9' ? c2-'0' : (c2 | 0x20) - 'a' + 10;
		out[i/2] = (unsigned char)((hi << 4) | lo);
	}
	return (int)(n / 2);
}

/* RFC 5054 Appendix B uses the 1024-bit group; our implementation is the
 * 3072-bit group, so exercise the full 3072-bit/SHA-512 exchange here, and
 * verify RFC 8032 TEST 1/2 vectors for Ed25519. */
static void test_srp(void) {
	static const char a_hex[] =
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	static const char b_hex[] =
		"fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210"
		"fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
	static const char salt_hex[] = "00112233445566778899aabbccddeeff";
	static const char expect_A[] =
		"76D3515E1B69CE87D19E1B97CF61D36666CB7B0231A4C43E019CEDCCEE477D08D694E8B2083161806F3F28353AB927531E52B0CD176A80567EFFC55A32A096C7419DA9029C80E4DF842E20874F7A11B226B34472FE203F7E74AF081F45F17FFD87B1C225A4582BBD0F4EEBEB7E4B0088DF9BB30FC775DA6FF189A988432002D359908D11E2B3F31814BE77171F3B4269842A66EB91719E9249413904627769011A301ECADCFE37678DAD4D5A6CB1BF3076ECB7139C535614308EA82F927FF8FC1F86000CB69E5CE86A5FF17E33AA7F60D423DB214216D20D11368016D533087895D9F5A314E5D16BD0C79A22C9000D196269FF0FCEF8BF449F4540BC0593B08E30AC6E8706E9F6F06867BEAD9C3005031B02B157838BA6E4A22F4279A1BD9408F8B3C415E96E63E7B3B29AFB5E8030B81F8BB66A76C054E96DA52B9BE35152A80CE620D20577AB52C6BE2961B57D04960FBD764B485701918518206246EB47DE855D66C2BC5D6DCDA6274C6B70A87A0EFF9FF30129369641707BABE1CF501271";
	static const char expect_K[] =
		"0762F2F6B5E76F6D640BD4685EFC63DC7C2F309C6EA3D9EE7E2B30533DC79B33A05D9D1F1FDE84CBF0A22B6EAB7DC72646E32E99161A37C3B7C67A58AC8CAA59";
	static const char expect_M[] =
		"A472D81C4DAA6F4EAF4262393F702B8014D82100A0A838EB0C42854F4DBF5AFD4EF5A5450AB0A476950A628CB73492EE7D6B60C640AC390379CC1300B339C4DB";
	struct atv_srp s;
	unsigned char a[64], b[64], salt[16];
	unsigned char A[ATV_SRP_NBYTES], B[ATV_SRP_NBYTES], proof[64], sproof[64];
	memset(&s, 0, sizeof s);
	hex2bin(a_hex, a, sizeof a);
	hex2bin(b_hex, b, sizeof b);
	hex2bin(salt_hex, salt, sizeof salt);
	atv_srp_client_start(&s, A, a);
	ok("srp client A matches srptools", hexeq(A, sizeof A, expect_A));
	atv_srp_server_start(&s, salt, "Pair-Setup", "3939", B, b);
	atv_srp_client_finish(&s, A, B, salt, sizeof salt, "Pair-Setup", "3939", a);
	ok("srp client K matches srptools", hexeq(s.K, sizeof s.K, expect_K));
	ok("srp client M matches srptools", hexeq(s.M, sizeof s.M, expect_M));
	/* server side verifies the client proof and makes its proof */
	ok("srp server accepts client proof",
	    atv_srp_server_finish(&s, A, s.M, 64) == 1);
	atv_srp_server_proof(&s, A, proof);
	ok("srp client verifies server proof",
	    atv_srp_client_verify(&s, A, proof, 64) == 1);
	(void)sproof;

	/* The resumable client gives the same vectors whatever the slice. */
	{
		static const unsigned budgets[] = { 1, 7, 40, 0 };
		size_t i;
		for (i = 0; i < sizeof budgets / sizeof budgets[0]; i++) {
			static struct atv_srp c;
			unsigned char A2[ATV_SRP_NBYTES];
			unsigned steps = 0;
			char name[96];
			memset(&c, 0, sizeof c);
			atv_srp_client_start_begin(&c, a);
			while (!atv_srp_client_start_step(&c, budgets[i], A2)) steps++;
			atv_srp_client_finish_begin(&c, A2, B, salt, sizeof salt,
			    "Pair-Setup", "3939", a);
			while (!atv_srp_client_finish_step(&c, budgets[i])) steps++;
			snprintf(name, sizeof name, "srp resumable, %u per slice: A, K and M match srptools",
			    budgets[i]);
			ok(name, hexeq(A2, sizeof A2, expect_A) &&
			    hexeq(c.K, sizeof c.K, expect_K) && hexeq(c.M, sizeof c.M, expect_M));
			if (budgets[i] == 1) {
				/* 654 multiplications for A and 1,960 for the PIN check
				 * (g^x plus the trimmed S), 4,510 before the trim */
				snprintf(name, sizeof name,
				    "srp resumable, 1 per slice: the work is cut into %u slices", steps);
				ok(name, steps > 2550 && steps < 2650);
			}
			if (!budgets[i]) ok("srp resumable, no limit: one step each", steps == 0);
		}
	}
}

/* a + u*x, the exponent of S, as plain big-endian integers. u*x < 2^1024 < N
 * and a < 2^512, so this equals the client's (a + u*x mod N) mod N. */
static void srp_exponent(unsigned char out[ATV_SRP_NBYTES],
    const unsigned char a[64], const unsigned char u[64], const unsigned char x[64]) {
	unsigned acc[ATV_SRP_NBYTES];
	int i, j;
	memset(acc, 0, sizeof acc);
	for (i = 0; i < 64; i++)
		for (j = 0; j < 64; j++)
			acc[ATV_SRP_NBYTES - 1 - ((63 - i) + (63 - j))] += (unsigned)u[i] * x[j];
	for (i = 0; i < 64; i++) acc[ATV_SRP_NBYTES - 64 + i] += a[i];
	for (i = ATV_SRP_NBYTES - 1; i > 0; i--) {
		acc[i - 1] += acc[i] >> 8;
		acc[i] &= 0xFF;
	}
	for (i = 0; i < ATV_SRP_NBYTES; i++) out[i] = (unsigned char)acc[i];
}

/* Trimming the exponent to its low ATV_SRP_EXP_BYTES is exact when the high
 * bytes are zero, whatever a, u and x are. */
static void test_srp_trim(void) {
	static const char N_hex[] =
		"FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74"
		"020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F143"
		"74FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
		"EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"
		"98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB9"
		"ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3BE3"
		"9E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF69558171839"
		"95497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33A8"
		"5521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7AB"
		"F5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864D8"
		"7602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E208E2"
		"4FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF";
	static uint32_t tmp[(ATV_SRP_I31_WORDS + 4) * 16 + 32];
	unsigned char nb[ATV_SRP_NBYTES], seed[32], a[64], u[64], x[64];
	unsigned char e[ATV_SRP_NBYTES], zero[ATV_SRP_NBYTES - ATV_SRP_EXP_BYTES];
	uint32_t N[ATV_SRP_I31_WORDS], b1[ATV_SRP_I31_WORDS], b2[ATV_SRP_I31_WORDS];
	int i, fits = 0, same = 0;
	hex2bin(N_hex, nb, sizeof nb);
	br_i31_decode(N, nb, sizeof nb);
	memset(zero, 0, sizeof zero);
	memset(seed, 0, sizeof seed);
	for (i = 0; i < 1000; i++) {
		seed[0] = (unsigned char)i;
		seed[1] = (unsigned char)(i >> 8);
		atv_random_seed(seed);
		atv_random(a, 64);
		atv_random(u, 64);
		atv_random(x, 64);
		if (i == 0) { memset(a, 0xFF, 64); memset(u, 0xFF, 64); memset(x, 0xFF, 64); }
		srp_exponent(e, a, u, x);
		if (!memcmp(e, zero, sizeof zero)) fits++;
		if (i < 16) {
			unsigned char base[ATV_SRP_NBYTES];
			atv_random(base, sizeof base);
			base[0] &= 0x7F;
			memset(b1, 0, sizeof b1);
			br_i31_decode(b1, base, sizeof base);
			b1[0] = N[0];
			memcpy(b2, b1, sizeof b2);
			br_i31_modpow_opt(b1, e, ATV_SRP_NBYTES, N, br_i31_ninv31(N[1]),
			    tmp, sizeof tmp / sizeof tmp[0]);
			br_i31_modpow_opt(b2, e + sizeof zero, ATV_SRP_EXP_BYTES, N,
			    br_i31_ninv31(N[1]), tmp, sizeof tmp / sizeof tmp[0]);
			if (!memcmp(b1, b2, sizeof b1)) same++;
		}
	}
	ok("srp exponent a + u*x fits in 129 bytes for 1,000 seeds (and the largest a, u, x)",
	    fits == 1000);
	ok("srp trimmed exponent gives the same S as the 384-byte one (16 seeds)",
	    same == 16);

	/* The trimmed client agrees with the in-house server across seeds. */
	{
		static struct atv_srp c, sv;
		unsigned char A[ATV_SRP_NBYTES], B[ATV_SRP_NBYTES], bpriv[64], salt[16];
		int agree = 0;
		for (i = 0; i < 24; i++) {
			seed[0] = (unsigned char)i;
			seed[1] = 0x5A;
			atv_random_seed(seed);
			atv_random(a, 64);
			atv_random(bpriv, 64);
			atv_random(salt, 16);
			memset(&c, 0, sizeof c);
			memset(&sv, 0, sizeof sv);
			atv_srp_client_start(&c, A, a);
			atv_srp_server_start(&sv, salt, "Pair-Setup", "3939", B, bpriv);
			atv_srp_client_finish(&c, A, B, salt, sizeof salt, "Pair-Setup", "3939", a);
			if (atv_srp_server_finish(&sv, A, c.M, 64) == 1 &&
			    !memcmp(c.K, sv.K, 64)) agree++;
		}
		ok("srp trimmed client and server agree on K and the proof (24 seeds)", agree == 24);
	}
}

/* A public value A with a zero first byte (about 1 in 256 pairings). The
 * TV's proof H(A|M|K) hashes A without leading zeros. */
static void test_srp_zero_lead(void) {
	static const char seed_hex[] =
		"e601000000000000000000000000000000000000000000000000000000000007";
	static struct atv_srp c, sv;
	unsigned char seed[32], a[64], bpriv[64], salt[16];
	unsigned char A[ATV_SRP_NBYTES], B[ATV_SRP_NBYTES], proof[64];
	struct atv_buf b;
	hex2bin(seed_hex, seed, sizeof seed);
	atv_random_seed(seed);
	atv_random(a, 64);
	memset(bpriv, 0x42, sizeof bpriv);
	memset(salt, 0x24, sizeof salt);
	memset(&c, 0, sizeof c);
	memset(&sv, 0, sizeof sv);
	atv_srp_client_start(&c, A, a);
	ok("srp zero-lead seed gives an A with a zero first byte", A[0] == 0 && A[1] != 0);
	atv_srp_server_start(&sv, salt, "Pair-Setup", "3939", B, bpriv);
	atv_srp_client_finish(&c, A, B, salt, sizeof salt, "Pair-Setup", "3939", a);
	ok("srp zero-lead A: server accepts the client proof", atv_srp_server_finish(&sv, A, c.M, 64) == 1);
	atv_buf_init(&b);
	atv_buf_put(&b, A + 1, ATV_SRP_NBYTES - 1);
	atv_buf_put(&b, c.M, 64);
	atv_buf_put(&b, c.K, 64);
	atv_sha512(proof, b.data, b.len);
	atv_buf_free(&b);
	ok("srp zero-lead A: client accepts the TV's proof over minimal A",
	    atv_srp_client_verify(&c, A, proof, 64) == 1);
	atv_buf_init(&b);
	atv_buf_put(&b, A, ATV_SRP_NBYTES);
	atv_buf_put(&b, c.M, 64);
	atv_buf_put(&b, c.K, 64);
	atv_sha512(proof, b.data, b.len);
	atv_buf_free(&b);
	ok("srp zero-lead A: a proof over the padded A is refused",
	    atv_srp_client_verify(&c, A, proof, 64) == 0);
}

/* RFC 8032 section 7.1, TEST 1 and TEST 2. */
static void test_ed25519(void) {
	static const char seed1[] =
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
	static const char pub1[] =
		"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
	static const char sig1[] =
		"e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
		"5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b";
	static const char seed2[] =
		"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb";
	static const char pub2[] =
		"3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c";
	static const char sig2[] =
		"ab13db465cd6652625c5a4d91d05a28b2981e90a7042ccac1d33d161831be561e"
		"7af3691f8448e90765acab905474bf6b0d0aa68432aee2c68b56378c50d7e06";
	unsigned char sk[64], pk[32], seed[32], msg[3] = { 0x72, 0, 0 }, sig[64];
	hex2bin(seed1, seed, sizeof seed);
	atv_ed25519_key_pair(sk, pk, seed);
	ok("ed25519 RFC8032 test1 public key", hexeq(pk, 32, pub1));
	atv_ed25519_sign(sig, sk, msg, 0);
	ok("ed25519 RFC8032 test1 signature", hexeq(sig, 64, sig1));
	ok("ed25519 RFC8032 test1 verify", atv_ed25519_check(sig, pk, msg, 0));
	msg[0] = 0xaf; msg[1] = 0x82;
	hex2bin(seed2, seed, sizeof seed);
	atv_ed25519_key_pair(sk, pk, seed);
	ok("ed25519 RFC8032 test2 public key", hexeq(pk, 32, pub2));
	atv_ed25519_sign(sig, sk, msg, 2);
	ok("ed25519 RFC8032 test2 signature", hexeq(sig, 64, sig2));
	ok("ed25519 RFC8032 test2 verify", atv_ed25519_check(sig, pk, msg, 2));
}

static void test_bplist(void) {
	struct atv_plist p;
	struct atv_plist_view v;
	struct atv_plist_obj o, o2;
	uint32_t k1, k2, k3, val1, val2, val3, arr, root;
	unsigned char *out = NULL;
	size_t out_len = 0;
	atv_plist_init(&p);
	k1 = atv_plist_string(&p, "name");
	k2 = atv_plist_string(&p, "items");
	k3 = atv_plist_string(&p, "flag");
	val1 = atv_plist_string(&p, "Apple TV");
	val2 = atv_plist_int(&p, 62077);
	val3 = atv_plist_int(&p, 7000);
	{
		uint32_t refs[2];
		refs[0] = val2; refs[1] = val3;
		arr = atv_plist_array(&p, refs, 2);
	}
	{
		uint32_t keys[3], vals[3];
		keys[0]=k1; keys[1]=k2; keys[2]=k3;
		vals[0]=val1; vals[1]=arr; vals[2]=atv_plist_bool(&p, 1);
		root = atv_plist_dict(&p, keys, vals, 3);
	}
	ok("bplist finish", atv_plist_finish(&p, root, &out, &out_len) == 0);
	ok("bplist open", atv_plist_open(&v, out, out_len) == 0);
	ok("bplist top", v.top == root);
	ok("bplist dict string", atv_plist_dict_get(&v, v.top, "name", &o) &&
	    o.type == 0x5 && o.n == 8 && !memcmp(o.p, "Apple TV", 8));
	ok("bplist dict bool", atv_plist_dict_get(&v, v.top, "flag", &o) && o.type == 0x0 && o.i == 1);
	ok("bplist dict array", atv_plist_dict_get(&v, v.top, "items", &o) && o.type == 0xA);
	{
		uint64_t arr_idx = 0;
		struct atv_plist_obj d;
		atv_plist_obj_at(&v, v.top, &d);
		for (size_t k = 0; k < d.n; k++) {
			struct atv_plist_obj ko;
			uint64_t kref = 0, j;
			for (j = 0; j < v.ref_size; j++) kref = (kref << 8) | d.p[k * v.ref_size + j];
			atv_plist_obj_at(&v, kref, &ko);
			if (ko.type == 0x5 && ko.n == 5 && !memcmp(ko.p, "items", 5)) {
				arr_idx = 0;
				for (j = 0; j < v.ref_size; j++) arr_idx = (arr_idx << 8) | d.p[(d.n + k) * v.ref_size + j];
			}
		}
		ok("bplist array element 0", atv_plist_array_at(&v, arr_idx, 0, &o2) && o2.i == 62077);
		ok("bplist array element 1", atv_plist_array_at(&v, arr_idx, 1, &o2) && o2.i == 7000);
	}
	/* nested path */
	ok("bplist path", atv_plist_path(&v, v.top,
	    (const char *const[]){ "items", NULL }, 1, &o) && o.type == 0xA);
	free(out);
	atv_plist_free(&p);
}

static void test_protobuf(void) {
	struct atv_buf b;
	struct atv_pb_field f;
	struct atv_mrp m;
	atv_buf_init(&b);
	atv_pb_uint(&b, 1, 15);
	atv_pb_bytes(&b, 2, "abc", 3);
	atv_pb_uint(&b, 9, 0x80);
	atv_pb_fixed64(&b, 20, 0x0102030405060708ULL);
	atv_pb_fixed32(&b, 21, 0x11223344);
	atv_pb_uint(&b, 30, 300);
	ok("pb find varint", atv_pb_find(b.data, b.len, 1, 0, &f) && f.v == 15);
	ok("pb find bytes", atv_pb_find(b.data, b.len, 2, 2, &f) && f.n == 3 && !memcmp(f.p, "abc", 3));
	ok("pb find bool", atv_pb_find(b.data, b.len, 9, 0, &f) && f.v == 0x80);
	ok("pb find fixed64", atv_pb_find(b.data, b.len, 20, 1, &f) && f.v == 0x0102030405060708ULL);
	ok("pb find fixed32", atv_pb_find(b.data, b.len, 21, 5, &f) && f.v == 0x11223344);
	ok("pb find last", atv_pb_find(b.data, b.len, 30, 0, &f) && f.v == 300);
	ok("pb missing", !atv_pb_find(b.data, b.len, 99, 0, &f));
	atv_buf_free(&b);

	atv_mrp_init(&m, 8, "ABC");
	atv_mrp_extension(&m, 13);
	atv_mrp_bytes(&m, 1, "\x00\x01\x02", 3);
	atv_buf_init(&b);
	atv_mrp_append_framed(&m, &b);
	{
		/* outer is varint length then ProtocolMessage */
		const unsigned char *p = b.data;
		uint64_t len = 0; unsigned sh = 0;
		while (*p & 0x80) { len |= (uint64_t)(*p & 0x7f) << sh; sh += 7; p++; }
		len |= (uint64_t)*p++ << sh;
		ok("mrp frame length", len == b.len - (size_t)(p - b.data));
		ok("mrp type", atv_pb_find(p, len, 1, 0, &f) && f.v == 8);
		ok("mrp identifier", atv_pb_find(p, len, 2, 2, &f) && f.n == 3 && !memcmp(f.p, "ABC", 3));
		ok("mrp extension path", atv_pb_path(p, len,
		    (const unsigned[]){13, 1}, 2, &f) && f.n == 3);
	}
	atv_buf_free(&b);
}

static void test_aead(void) {
	/* RFC 7539 section 2.8.2 AEAD example. */
	unsigned char key[32], nonce[12], aad[12], plain[128], out[128], dec[128], tag[16];
	static const char keyhex[] =
		"808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f";
	static const char noncehex[] = "070000004041424344454647";
	static const char aadhex[] = "50515253c0c1c2c3c4c5c6c7";
	static const char plainhex[] =
		"4c616469657320616e642047656e746c656d656e206f662074686520636c617373"
		"206f66202739393a204966204920636f756c64206f6666657220796f75206f6e6c"
		"79206f6e652074697020666f7220746865206675747572652c2073756e73637265"
		"656e20776f756c642062652069742e";
	static const char taghex[] = "1ae10b594f09e26a7e902ecbd0600691";
	hex2bin(keyhex, key, 32);
	hex2bin(noncehex, nonce, 12);
	hex2bin(aadhex, aad, 12);
	{
		int plen = hex2bin(plainhex, plain, sizeof plain);
		ok("rfc7539 plaintext length", plen == 114);
		atv_aead_encrypt(out, tag, key, nonce, aad, 12, plain, (size_t)plen);
		ok("chacha20-poly1305 tag", hexeq(tag, 16, taghex));
		ok("chacha20-poly1305 decrypt", atv_aead_decrypt(dec, key, nonce, aad, 12,
		    out, (size_t)plen, tag) && !memcmp(dec, plain, (size_t)plen));
	}
}

/* RFC 5869 Test Case 1 with SHA-512 (the HKDF hash HAP uses).
 * IKM 0x0b*22, salt 000102030405060708090a0b0c, info 0xf0..0xf9.
 * OKM is the first 32 bytes of the 42-byte SHA-512 output. */
static void test_hkdf(void) {
	unsigned char out[32], ikm[22], salt[13], info[10];
	static const char expect[] =
		"832390086CDA71FB47625BB5CEB168E4C8E26A1A16ED34D9FC7FE92C14815793";
	size_t i;
	for (i = 0; i < sizeof ikm; i++) ikm[i] = 0x0b;
	for (i = 0; i < sizeof salt; i++) salt[i] = (unsigned char)i;
	for (i = 0; i < sizeof info; i++) info[i] = (unsigned char)(0xf0 + i);
	atv_hkdf32(out, salt, sizeof salt, info, sizeof info, ikm, sizeof ikm);
	ok("hkdf sha512 RFC5869-tc1", hexeq(out, 32, expect));
}

/* HapSession framing: encrypt then decrypt a large payload, and reject a
 * tampered block. */
static void test_hap_framing(void) {
	struct atv_hap_crypt a, b;
	struct atv_buf wire, plain;
	unsigned char key[32];
	size_t i, done = 0;
	memset(&a, 0, sizeof a);
	memset(&b, 0, sizeof b);
	for (i = 0; i < 32; i++) key[i] = (unsigned char)i;
	atv_hap_set_keys(&a, key, key);
	atv_hap_set_keys(&b, key, key);
	atv_buf_init(&wire);
	atv_buf_init(&plain);
	{
		struct atv_buf pending;
		unsigned char *big = (unsigned char *)malloc(5000);
		atv_buf_init(&pending);
		for (i = 0; i < 5000; i++) big[i] = (unsigned char)(i * 7);
		ok("hap encrypt", atv_hap_encrypt(&a, &wire, big, 5000) == 0);
		ok("hap framing blocks", wire.len == 5000 + 5 * (2 + 16));
		/* Feed arbitrary network chunks; the caller keeps leftover bytes in
		 * pending across calls. */
		while (done < wire.len) {
			size_t chunk = wire.len - done;
			int r;
			if (chunk > 700) chunk = 700;
			atv_buf_put(&pending, wire.data + done, chunk);
			r = atv_hap_decrypt(&b, &pending, &plain);
			ok("hap decrypt step", r == 1);
			done += chunk;
		}
		atv_buf_free(&pending);
		ok("hap decrypted size", plain.len == 5000);
		ok("hap decrypted content", !memcmp(plain.data, big, 5000));
		/* Tamper with the last block. */
		wire.data[wire.len - 1] ^= 1;
		atv_buf_free(&plain);
		atv_buf_init(&plain);
		{
			struct atv_buf all;
			atv_buf_init(&all);
			atv_buf_put(&all, wire.data, wire.len);
			ok("hap bad tag rejected", atv_hap_decrypt(&b, &all, &plain) < 0);
			atv_buf_free(&all);
		}
		free(big);
	}
	atv_buf_free(&wire);
	atv_buf_free(&plain);
}

/* Generic scanner: unknown fields and types are skipped, including an
 * unknown length-delimited payload much larger than the fields we read. */
static void test_unknown_fields(void) {
	struct atv_buf b, big;
	struct atv_pb_field f;
	struct atv_buf inner;
	size_t i;
	atv_buf_init(&b);
	atv_buf_init(&big);
	for (i = 0; i < 4096; i++) atv_buf_u8(&big, 0x5a);
	atv_pb_bytes(&b, 77, big.data, big.len);
	atv_pb_uint(&b, 1, 42);
	atv_pb_fixed64(&b, 88, 1234);
	atv_pb_fixed32(&b, 89, 5678);
	atv_pb_bytes(&b, 90, "hello", 5);
	atv_pb_uint(&b, 2, 7);
	ok("unknown fields skipped", atv_pb_find(b.data, b.len, 1, 0, &f) && f.v == 42);
	ok("unknown fields: later field", atv_pb_find(b.data, b.len, 2, 0, &f) && f.v == 7);
	ok("unknown fields: bytes", atv_pb_find(b.data, b.len, 90, 2, &f) &&
	    f.n == 5 && !memcmp(f.p, "hello", 5));
	/* Oversized/malformed: truncated length-delimited field must not parse. */
	atv_buf_init(&inner);
	atv_pb_uint(&inner, 1, 1);
	atv_pb_tag(&inner, 2, 2);
	atv_pb_varint(&inner, 100);
	atv_buf_put(&inner, "short", 5);
	ok("truncated protobuf rejected", !atv_pb_find(inner.data, inner.len, 3, 0, &f));
	atv_buf_free(&inner);
	atv_buf_free(&big);
	atv_buf_free(&b);
}

static void test_malformed_frames(void) {
	struct atv_buf b;
	unsigned char data[64];
	size_t consumed = 0, plen = 0;
	const unsigned char *payload = NULL;
	uint64_t seq = 0;
	char type[5], command[5];
	atv_buf_init(&b);
	atv_df_frame(&b, "sync", "comm", 0x0102030405060708ULL, "hello", 5);
	ok("data frame parse", atv_df_next(b.data, b.len, &consumed, &payload, &plen,
	    &seq, type, command) == 1 && plen == 5 && !memcmp(payload, "hello", 5) &&
	    !strcmp(type, "sync") && !strcmp(command, "comm") &&
	    seq == 0x0102030405060708ULL);
	/* A length below the header size is malformed, not a giant allocation. */
	memset(data, 0, sizeof data);
	data[3] = 4;
	ok("oversized header rejected", atv_df_next(data, sizeof data, &consumed, &payload,
	    &plen, &seq, type, command) < 0);
	/* Truncated frame asks for more data. */
	ok("short frame incomplete", atv_df_next(b.data, 10, &consumed, &payload,
	    &plen, &seq, type, command) == 0);
	atv_buf_free(&b);
}

/* The request head carries each header on its own line, with no stray bytes
 * before DACP-ID (bug 5), and a response header line without a colon is
 * skipped without reading past the received bytes (bug 6). */
static void test_http_heads(void) {
	static const char colonless[] = "RTSP/1.0 200 OK\r\nServer\r\n\r\n";
	struct atv_buf b;
	struct atv_http_head h;
	unsigned char *exact;
	const char *ua, *dacp;
	atv_buf_init(&b);
	atv_http_request(&b, "POST", "/feedback", 3, "ABCDEF0123456789", 1, NULL, NULL, NULL, 0);
	atv_buf_u8(&b, 0);
	ua = strstr((const char *)b.data, "User-Agent: AirPlay/550.10\r\n");
	dacp = strstr((const char *)b.data, "\r\nDACP-ID: ABCDEF0123456789\r\n");
	ok("request: DACP-ID follows User-Agent with no stray bytes", ua && dacp &&
	    dacp == ua + strlen("User-Agent: AirPlay/550.10"));
	atv_buf_free(&b);
	exact = malloc(sizeof colonless - 1);
	memcpy(exact, colonless, sizeof colonless - 1);
	ok("response: colon-less header line parses",
	    atv_http_parse_response(&h, exact, sizeof colonless - 1) == 1 && h.status == 200);
	ok("response: colon-less Server line copies nothing", h.server[0] == 0);
	free(exact);
}

int main(void) {
	test_aead();
	test_srp();
	test_srp_trim();
	test_srp_zero_lead();
	test_ed25519();
	test_bplist();
	test_protobuf();
	test_unknown_fields();
	test_malformed_frames();
	test_hap_framing();
	test_hkdf();
	test_http_heads();
	printf("%s (%d failures)\n", fails ? "FAIL" : "ALL PASS", fails);
	return fails ? 1 : 0;
}
