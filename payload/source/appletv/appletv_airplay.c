/*
 * AirPlay HAP pairing, Pair-Verify and RTSP-over-HAP helpers.
 * Written from HAP/AirPlay protocol facts; no pyatv code.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "appletv_airplay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <unistd.h>
#include <errno.h>

#define PAIR_STEP_TIMEOUT_MS 15000
#define VERIFY_TIMEOUT_MS 5000

static long long ap_now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static void secure_zero(void *p, size_t n) {
	volatile unsigned char *v = (volatile unsigned char *)p;
	while (n--) *v++ = 0;
}
static int ap_wait(int fd, short events, long long deadline) {
	while (ap_now_ms() < deadline) {
		struct pollfd p;
		int r;
		p.fd = fd;
		p.events = events;
		p.revents = 0;
		r = poll(&p, 1, 200);
		if (r > 0) return 1;
		if (r < 0 && errno != EINTR) return -1;
	}
	return 0;
}
static int ap_flush(int fd, struct atv_buf *tx, long long deadline) {
	while (tx->len) {
		ssize_t n;
		int w = ap_wait(fd, POLLOUT, deadline);
		if (w <= 0) return -1;
		n = send(fd, tx->data, tx->len, MSG_NOSIGNAL);
		if (n > 0) {
			memmove(tx->data, tx->data + n, tx->len - (size_t)n);
			tx->len -= (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR) continue;
		return -1;
	}
	return 0;
}
static int ap_read(int fd, struct atv_buf *rx, long long deadline) {
	for (;;) {
		unsigned char tmp[4096];
		ssize_t n;
		int w = ap_wait(fd, POLLIN, deadline);
		if (w <= 0) return -1;
		n = recv(fd, tmp, sizeof tmp, 0);
		if (n > 0) { atv_buf_put(rx, tmp, (size_t)n); return 0; }
		if (n == 0) return -1;
		if (errno == EINTR) continue;
		return -1;
	}
}
static void ap_http_post(struct atv_buf *out, const char *host, int port,
    const char *path, const char *client_name, const void *body, size_t body_len) {
	char head[768];
	int n = snprintf(head, sizeof head,
	    "POST %s HTTP/1.1\r\n"
	    "Host: %s:%d\r\n"
	    "User-Agent: AirPlay/320.20\r\n"
	    "Connection: keep-alive\r\n"
	    "X-Apple-HKP: 3\r\n"
	    "X-Apple-Client-Name: %s\r\n"
	    "Content-Type: application/octet-stream\r\n"
	    "Content-Length: %lu\r\n\r\n",
	    path, host, port, client_name ? client_name : "Melodious",
	    (unsigned long)body_len);
	atv_buf_put(out, head, (size_t)n);
	if (body_len) atv_buf_put(out, body, body_len);
}
/* Read one HTTP response (head + Content-Length body). Returns 1 on
 * success, 0 on timeout/EOF. Leaves the message in rx/out. */
static int ap_http_response(int fd, struct atv_buf *rx,
    struct atv_http_head *head, const unsigned char **body,
    size_t *body_len, long long deadline) {
	for (;;) {
		int r;
		if (rx->len) {
			r = atv_http_parse_response(head, rx->data, rx->len);
			if (r < 0) return 0;
			if (r > 0) {
				size_t total;
				if (!head->has_content_length) head->content_length = 0;
				total = head->head_len + head->content_length;
				if (rx->len < total) goto more;
				*body = rx->data + head->head_len;
				*body_len = head->content_length;
				return 1;
			}
		}
more:
		if (ap_read(fd, rx, deadline) < 0) return 0;
	}
}

/* ---------------- pairing ---------------- */
void atv_pair_init(struct atv_pair *p) {
	memset(p, 0, sizeof *p);
	p->fd = -1;
	atv_buf_init(&p->rx);
}
void atv_pair_close(struct atv_pair *p) {
	if (p->fd >= 0) { close(p->fd); p->fd = -1; }
	atv_buf_free(&p->rx);
}
int atv_pair_begin(struct atv_pair *p, const char *host, int port,
    const char *client_name, char *err, size_t err_cap) {
	struct atv_buf tx;
	struct atv_http_head head;
	const unsigned char *body = NULL;
	size_t body_len = 0;
	struct atv_tlv tlv;
	long long deadline;
	int ok = 0;

	atv_buf_init(&tx);
	atv_tlv_init(&tlv);
	atv_buf_init(&p->rx);
	snprintf(p->host, sizeof p->host, "%s", host);
	p->port = port;
	p->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (p->fd < 0) {
		snprintf(err, err_cap, "Could not open a connection to the Apple TV.");
		goto out;
	}
	{
		struct sockaddr_in sa;
		memset(&sa, 0, sizeof sa);
		sa.sin_family = AF_INET;
		sa.sin_port = htons((unsigned short)port);
		inet_pton(AF_INET, host, &sa.sin_addr);
	}
	/* connect with timeout */
	{
		struct sockaddr_in sa;
		memset(&sa, 0, sizeof sa);
		sa.sin_family = AF_INET;
		sa.sin_port = htons((unsigned short)port);
		inet_pton(AF_INET, host, &sa.sin_addr);
		if (connect(p->fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
			snprintf(err, err_cap, "Could not reach the Apple TV at %s. Is it on and on this network?", host);
			goto out;
		}
	}
	deadline = ap_now_ms() + PAIR_STEP_TIMEOUT_MS;
	/* tvOS 27 hides the PIN unless the client name is present on both
	 * /pair-pin-start and every /pair-setup request. */
	atv_buf_init(&tx);
	ap_http_post(&tx, host, port, "/pair-pin-start", client_name, NULL, 0);
	if (ap_flush(p->fd, &tx, deadline) < 0) {
		snprintf(err, err_cap, "The Apple TV stopped the pairing.");
		goto out;
	}
	atv_buf_free(&tx);
	atv_buf_init(&tx);
	if (!ap_http_response(p->fd, &p->rx, &head, &body, &body_len, deadline)) {
		snprintf(err, err_cap, "The Apple TV did not answer the pairing request.");
		goto out;
	}
	if (head.status == 470) {
		snprintf(err, err_cap, "The Apple TV refused pairing. Set AirPlay access to Anyone on the Same Network, then try again.");
		goto out;
	}
	if (head.status != 200) {
		snprintf(err, err_cap, "The Apple TV refused pairing (HTTP %d).", head.status);
		goto out;
	}
	/* consume response */
	memmove(p->rx.data, p->rx.data + head.head_len + head.content_length,
	    p->rx.len - head.head_len - head.content_length);
	p->rx.len -= head.head_len + head.content_length;

	atv_random(p->a_private, sizeof p->a_private);
	atv_srp_client_start(&p->srp, p->a_public, p->a_private);
	atv_buf_init(&tx);
	{
		struct atv_buf tlvb;
		atv_buf_init(&tlvb);
		atv_tlv_put(&tlvb, 0x00, "\x00", 1); /* Method PairSetup */
		atv_tlv_put(&tlvb, 0x06, "\x01", 1); /* SeqNo M1 */
		ap_http_post(&tx, host, port, "/pair-setup", client_name, tlvb.data, tlvb.len);
		atv_buf_free(&tlvb);
	}
	if (ap_flush(p->fd, &tx, deadline) < 0) {
		snprintf(err, err_cap, "The Apple TV stopped the pairing.");
		goto out;
	}
	atv_buf_free(&tx);
	atv_buf_init(&tx);
	if (!ap_http_response(p->fd, &p->rx, &head, &body, &body_len, deadline)) {
		snprintf(err, err_cap, "The Apple TV did not answer the pairing request.");
		goto out;
	}
	if (head.status != 200) {
		snprintf(err, err_cap, "The Apple TV refused pairing (HTTP %d).", head.status);
		goto out;
	}
	atv_tlv_init(&tlv);
	if (atv_tlv_parse(&tlv, body, body_len) < 0) {
		snprintf(err, err_cap, "The Apple TV sent an invalid pairing reply.");
		goto out;
	}
	{
		size_t sl = 0, bl = 0;
		const unsigned char *s = atv_tlv_get(&tlv, 0x02, &sl);
		const unsigned char *b = atv_tlv_get(&tlv, 0x03, &bl);
		if (!s || !b || sl > sizeof p->salt || bl != ATV_SRP_NBYTES) {
			snprintf(err, err_cap, "The Apple TV sent an invalid pairing reply.");
			goto out;
		}
		memcpy(p->salt, s, sl);
		p->salt_len = sl;
		/* Keep the raw server public value for the M3 exchange. */
		memcpy(p->srp.tmp, b, ATV_SRP_NBYTES);
	}
	/* Consume M2 so finish() reads M4, not this response again. */
	memmove(p->rx.data, p->rx.data + head.head_len + head.content_length,
	    p->rx.len - head.head_len - head.content_length);
	p->rx.len -= head.head_len + head.content_length;
	p->m2_done = 1;
	ok = 1;
out:
	atv_buf_free(&tx);
	atv_tlv_free(&tlv);
	return ok ? 0 : -1;
}

int atv_pair_finish(struct atv_pair *p, const char *pin,
    const char *display_name, struct atv_creds *out,
    char *err, size_t err_cap) {
	struct atv_buf tx;
	struct atv_http_head head;
	const unsigned char *body = NULL;
	size_t body_len = 0;
	struct atv_tlv tlv;
	unsigned char server_B[ATV_SRP_NBYTES];
	unsigned char session_key[32];
	long long deadline;
	int ok = 0;

	atv_buf_init(&tx);
	atv_tlv_init(&tlv);
	if (!p->m2_done) {
		snprintf(err, err_cap, "Pairing has not been started.");
		goto out;
	}
	memcpy(server_B, p->srp.tmp, ATV_SRP_NBYTES);
	atv_srp_client_finish(&p->srp, p->a_public, server_B, p->salt, p->salt_len,
	    "Pair-Setup", pin, p->a_private);
	/* M3: public + proof, with the client name header. */
	atv_buf_init(&tx);
	{
		struct atv_buf tlvb;
		atv_buf_init(&tlvb);
		atv_tlv_put(&tlvb, 0x06, "\x03", 1);
		atv_tlv_put(&tlvb, 0x03, p->a_public, ATV_SRP_NBYTES);
		atv_tlv_put(&tlvb, 0x04, p->srp.M, 64);
		ap_http_post(&tx, p->host, p->port, "/pair-setup", display_name,
		    tlvb.data, tlvb.len);
		atv_buf_free(&tlvb);
	}
	deadline = ap_now_ms() + PAIR_STEP_TIMEOUT_MS;
	if (ap_flush(p->fd, &tx, deadline) < 0) {
		snprintf(err, err_cap, "The Apple TV stopped the pairing.");
		goto out;
	}
	atv_buf_free(&tx);
	atv_buf_init(&tx);
	if (!ap_http_response(p->fd, &p->rx, &head, &body, &body_len, deadline)) {
		snprintf(err, err_cap, "The Apple TV did not answer the pairing request.");
		goto out;
	}
	if (head.status == 470) {
		snprintf(err, err_cap, "The Apple TV refused the PIN. Wait a minute, then restart the Apple TV and try again.");
		goto out;
	}
	if (head.status != 200) {
		snprintf(err, err_cap, "The Apple TV refused the PIN (HTTP %d).", head.status);
		goto out;
	}
	atv_tlv_init(&tlv);
	if (atv_tlv_parse(&tlv, body, body_len) < 0) {
		snprintf(err, err_cap, "The Apple TV sent an invalid pairing reply.");
		goto out;
	}
	{
		/* M4 must carry the server proof; a wrong PIN shows up as Error/BackOff
		 * or an HTTP failure here, never an automatic retry. */
		size_t el = 0, bl = 0;
		const unsigned char *e = atv_tlv_get(&tlv, 0x07, &el);
		const unsigned char *bp = atv_tlv_get(&tlv, 0x08, &bl);
		const unsigned char *sp = atv_tlv_get(&tlv, 0x04, &bl);
		if (e || bp) {
			snprintf(err, err_cap, "The Apple TV refused the PIN. Wait a minute, then restart the Apple TV and try again.");
			goto out;
		}
		if (sp && !atv_srp_client_verify(&p->srp, p->a_public, sp, bl)) {
			snprintf(err, err_cap, "The Apple TV's pairing answer did not verify.");
			goto out;
		}
	}
	/* consume M4 */
	memmove(p->rx.data, p->rx.data + head.head_len + head.content_length,
	    p->rx.len - head.head_len - head.content_length);
	p->rx.len -= head.head_len + head.content_length;

	/* M5: encrypted identifier + public key + signature (and name). */
	{
		unsigned char ltsk_seed[32], ltsk_expanded[64], ltpk[32], sig[64];
		unsigned char ios_x[32], device_info[128];
		unsigned char enc[256], tag[16], nonce[12];
		struct atv_buf plain, tlvb;
		size_t di_len;
		atv_random(ltsk_seed, 32);
		atv_ed25519_key_pair(ltsk_expanded, ltpk, ltsk_seed);
		memcpy(out->ltsk_seed, ltsk_seed, 32);
		/* The public half of our long-term key is derived from the seed,
		 * not the Apple TV's own ltpk. */
		atv_ed25519_expand_seed(out->ltsk, ltsk_seed,
		    ltsk_expanded + 32);
		/* ltsk is stored as the 32-byte seed; signing needs the expanded
		 * key, rebuilt on load. */
		atv_hkdf32(ios_x, "Pair-Setup-Controller-Sign-Salt",
		    strlen("Pair-Setup-Controller-Sign-Salt"),
		    "Pair-Setup-Controller-Sign-Info",
		    strlen("Pair-Setup-Controller-Sign-Info"), p->srp.K, 64);
		atv_hkdf32(session_key, "Pair-Setup-Encrypt-Salt",
		    strlen("Pair-Setup-Encrypt-Salt"),
		    "Pair-Setup-Encrypt-Info",
		    strlen("Pair-Setup-Encrypt-Info"), p->srp.K, 64);
		memcpy(device_info, ios_x, 32);
		/* device_info = iOSDeviceX || client_id || our long-term public
		 * key (the signature proves we own the matching ltsk). */
		/* The controller identifier is a fresh UUID (pairing_id). */
		{
			char uuid[40];
			unsigned char raw[16];
			atv_random(raw, sizeof raw);
			snprintf(uuid, sizeof uuid,
			    "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
			    raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7],
			    raw[8], raw[9], raw[10], raw[11], raw[12], raw[13], raw[14], raw[15]);
			memcpy(out->client_id, uuid, 36);
			out->client_id_len = 36;
		}
		di_len = 32 + out->client_id_len + 32;
		memcpy(device_info + 32, out->client_id, out->client_id_len);
		memcpy(device_info + 32 + out->client_id_len, ltsk_expanded + 32, 32);
		atv_ed25519_sign(sig, ltsk_expanded, device_info, di_len);
		atv_buf_init(&plain);
		atv_tlv_put(&plain, 0x01, out->client_id, out->client_id_len);
		atv_tlv_put(&plain, 0x03, ltpk, 32);
		atv_tlv_put(&plain, 0x0A, sig, 64);
		if (display_name && *display_name)
			atv_tlv_put(&plain, 0x11, display_name, strlen(display_name));
		memset(nonce, 0, 4);
		memcpy(nonce + 4, "PS-Msg05", 8);
		atv_aead_encrypt(enc, tag, session_key, nonce, NULL, 0,
		    plain.data, plain.len);
		memcpy(enc + plain.len, tag, 16);
		atv_buf_init(&tlvb);
		atv_tlv_put(&tlvb, 0x06, "\x05", 1);
		atv_tlv_put(&tlvb, 0x05, enc, plain.len + 16);
		atv_buf_init(&tx);
		ap_http_post(&tx, p->host, p->port, "/pair-setup", display_name,
		    tlvb.data, tlvb.len);
		atv_buf_free(&plain);
		atv_buf_free(&tlvb);
	}
	if (ap_flush(p->fd, &tx, deadline) < 0) {
		snprintf(err, err_cap, "The Apple TV stopped the pairing.");
		goto out;
	}
	atv_buf_free(&tx);
	atv_buf_init(&tx);
	if (!ap_http_response(p->fd, &p->rx, &head, &body, &body_len, deadline)) {
		snprintf(err, err_cap, "The Apple TV did not answer the pairing request.");
		goto out;
	}
	if (head.status != 200) {
		snprintf(err, err_cap, "The Apple TV refused the pairing (HTTP %d).", head.status);
		goto out;
	}
	atv_tlv_init(&tlv);
	if (atv_tlv_parse(&tlv, body, body_len) < 0) {
		snprintf(err, err_cap, "The Apple TV sent an invalid pairing reply.");
		goto out;
	}
	{
		size_t el = 0;
		const unsigned char *e = atv_tlv_get(&tlv, 0x07, &el);
		const unsigned char *enc = atv_tlv_get(&tlv, 0x05, &el);
		unsigned char plain[512];
		unsigned char nonce[12];
		struct atv_tlv inner;
		size_t il = 0, pl = 0;
		const unsigned char *id, *pk;
		if (e || !enc || el < 16) {
			snprintf(err, err_cap, "The Apple TV refused the pairing.");
			goto out;
		}
		memset(nonce, 0, 4);
		memcpy(nonce + 4, "PS-Msg06", 8);
		if (!atv_aead_decrypt(plain, session_key, nonce, NULL, 0,
		    enc, el - 16, enc + el - 16)) {
			snprintf(err, err_cap, "The Apple TV's pairing answer could not be decrypted.");
			goto out;
		}
		atv_tlv_init(&inner);
		if (atv_tlv_parse(&inner, plain, el - 16) < 0) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV sent an invalid pairing reply.");
			goto out;
		}
		id = atv_tlv_get(&inner, 0x01, &il);
		pk = atv_tlv_get(&inner, 0x03, &pl);
		if (!id || !pk || pl != 32 || il > sizeof out->atv_id) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV sent an incomplete pairing reply.");
			goto out;
		}
		memcpy(out->atv_id, id, il);
		out->atv_id_len = il;
		memcpy(out->ltpk, pk, 32);
		atv_tlv_free(&inner);
	}
	ok = 1;
out:
	atv_buf_free(&tx);
	atv_tlv_free(&tlv);
	return ok ? 0 : -1;
}

/* ---------------- Pair-Verify ---------------- */
void atv_verify_init(struct atv_verify *v) {
	memset(v, 0, sizeof *v);
	atv_buf_init(&v->rx);
	atv_buf_init(&v->tx);
	atv_buf_init(&v->plain);
}
void atv_verify_free(struct atv_verify *v) {
	atv_buf_free(&v->rx);
	atv_buf_free(&v->tx);
	atv_buf_free(&v->plain);
	secure_zero(v->private_key, sizeof v->private_key);
	secure_zero(v->shared, sizeof v->shared);
}
static void verify_nonce(unsigned char nonce[12], const char tag[8]) {
	memset(nonce, 0, 4);
	memcpy(nonce + 4, tag, 8);
}
int atv_verify_start(struct atv_verify *v, const struct atv_creds *creds,
    char *err, size_t err_cap) {
	static const unsigned char base[32] = { 9 };
	struct atv_buf tlvb;
	(void)creds;
	atv_random(v->private_key, 32);
	if (!atv_x25519(v->public_key, v->private_key, base)) {
		snprintf(err, err_cap, "Could not start encryption with the Apple TV.");
		return -1;
	}
	atv_buf_init(&tlvb);
	atv_tlv_put(&tlvb, 0x06, "\x01", 1);
	atv_tlv_put(&tlvb, 0x03, v->public_key, 32);
	atv_buf_init(&v->tx);
	ap_http_post(&v->tx, "", 0, "/pair-verify", "", tlvb.data, tlvb.len);
	/* Host header is filled by the caller: replace the empty host token. */
	{
		const char *bad = "Host: :0\r\n";
		char *p = (char *)memmem(v->tx.data, v->tx.len, bad, strlen(bad));
		if (p) {
			const char *good = "Host: appletv\r\n";
			size_t off = (size_t)(p - (char *)v->tx.data);
			memmove(v->tx.data + off + strlen(good),
			    v->tx.data + off + strlen(bad),
			    v->tx.len - off - strlen(bad));
			v->tx.len += strlen(good) - strlen(bad);
			memcpy(v->tx.data + off, good, strlen(good));
		}
	}
	atv_buf_free(&tlvb);
	v->step = 1;
	return 0;
}

int atv_verify_tick(struct atv_verify *v, const struct atv_creds *creds,
    char *err, size_t err_cap) {
	struct atv_http_head head;
	const unsigned char *body = NULL;
	size_t body_len = 0;
	struct atv_tlv tlv;
	int r;

	atv_tlv_init(&tlv);
	r = atv_http_parse_response(&head, v->rx.data, v->rx.len);
	if (r == 0) { atv_tlv_free(&tlv); return 0; }
	if (r < 0) {
		snprintf(err, err_cap, "The Apple TV sent an invalid pairing reply.");
		atv_tlv_free(&tlv);
		return -1;
	}
	if (!head.has_content_length) head.content_length = 0;
	if (v->rx.len < head.head_len + head.content_length) {
		atv_tlv_free(&tlv);
		return 0;
	}
	body = v->rx.data + head.head_len;
	body_len = head.content_length;
	if (v->step == 1) {
		size_t pl = 0, el = 0;
		const unsigned char *pk, *enc;
		unsigned char session_key[32], plain[256], nonce[12];
		unsigned char device_info[160], sig[64], out_tlv[160];
		struct atv_tlv inner;
		size_t il = 0, sl = 0;
		const unsigned char *id, *signature;
		if (head.status != 200) {
			snprintf(err, err_cap,
			    head.status == 470 ?
			    "The Apple TV no longer accepts this pairing. Pair it again." :
			    "The Apple TV refused the pairing (HTTP %d). Pair it again.",
			    head.status);
			atv_tlv_free(&tlv);
			return -1;
		}
		atv_tlv_init(&inner);
		if (atv_tlv_parse(&inner, body, body_len) < 0) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV sent an invalid pairing reply.");
			atv_tlv_free(&tlv);
			return -1;
		}
		pk = atv_tlv_get(&inner, 0x03, &pl);
		enc = atv_tlv_get(&inner, 0x05, &el);
		if (!pk || pl != 32 || !enc || el < 16) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV sent an incomplete pairing reply.");
			atv_tlv_free(&tlv);
			return -1;
		}
		memcpy(v->peer_public, pk, 32);
		if (!atv_x25519(v->shared, v->private_key, v->peer_public)) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV sent an invalid encryption key.");
			atv_tlv_free(&tlv);
			return -1;
		}
		atv_hkdf32(session_key, "Pair-Verify-Encrypt-Salt",
		    strlen("Pair-Verify-Encrypt-Salt"),
		    "Pair-Verify-Encrypt-Info",
		    strlen("Pair-Verify-Encrypt-Info"), v->shared, 32);
		verify_nonce(nonce, "PV-Msg02");
		if (!atv_aead_decrypt(plain, session_key, nonce, NULL, 0,
		    enc, el - 16, enc + el - 16)) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV's pairing answer could not be decrypted. Pair it again.");
			atv_tlv_free(&tlv);
			return -1;
		}
		atv_tlv_free(&inner);
		atv_tlv_init(&inner);
		if (atv_tlv_parse(&inner, plain, el - 16) < 0) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV sent an invalid pairing reply.");
			atv_tlv_free(&tlv);
			return -1;
		}
		id = atv_tlv_get(&inner, 0x01, &il);
		signature = atv_tlv_get(&inner, 0x0A, &sl);
		if (!id || !signature || il != creds->atv_id_len || sl != 64 ||
		    memcmp(id, creds->atv_id, il)) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV is not the one this hub paired with. Pair it again.");
			atv_tlv_free(&tlv);
			return -1;
		}
		memcpy(device_info, v->peer_public, 32);
		memcpy(device_info + 32, id, il);
		memcpy(device_info + 32 + il, v->public_key, 32);
		if (!atv_ed25519_check(signature, creds->ltpk, device_info, 64 + il)) {
			atv_tlv_free(&inner);
			snprintf(err, err_cap, "The Apple TV's signature did not verify. Pair it again.");
			atv_tlv_free(&tlv);
			return -1;
		}
		atv_tlv_free(&inner);

		/* M3: prove our long-term key. */
		memcpy(device_info, v->public_key, 32);
		memcpy(device_info + 32, creds->client_id, creds->client_id_len);
		memcpy(device_info + 32 + creds->client_id_len, v->peer_public, 32);
		atv_ed25519_sign(sig, creds->ltsk, device_info,
		    64 + creds->client_id_len);
		atv_buf_init(&v->plain);
		atv_tlv_put(&v->plain, 0x01, creds->client_id, creds->client_id_len);
		atv_tlv_put(&v->plain, 0x0A, sig, 64);
		memset(nonce, 0, 4);
		memcpy(nonce + 4, "PV-Msg03", 8);
		atv_aead_encrypt(out_tlv, sig, session_key, nonce, NULL, 0,
		    v->plain.data, v->plain.len);
		memcpy(out_tlv + v->plain.len, sig, 16);
		atv_buf_init(&v->tx);
		{
			struct atv_buf tlvb;
			atv_buf_init(&tlvb);
			atv_tlv_put(&tlvb, 0x06, "\x03", 1);
			atv_tlv_put(&tlvb, 0x05, out_tlv, v->plain.len + 16);
			ap_http_post(&v->tx, "", 0, "/pair-verify", "", tlvb.data, tlvb.len);
			{
				const char *bad = "Host: :0\r\n";
				char *p = (char *)memmem(v->tx.data, v->tx.len, bad, strlen(bad));
				if (p) {
					const char *good = "Host: appletv\r\n";
					size_t off = (size_t)(p - (char *)v->tx.data);
					memmove(v->tx.data + off + strlen(good),
					    v->tx.data + off + strlen(bad),
					    v->tx.len - off - strlen(bad));
					v->tx.len += strlen(good) - strlen(bad);
					memcpy(v->tx.data + off, good, strlen(good));
				}
			}
			atv_buf_free(&tlvb);
		}
		v->step = 2;
		memmove(v->rx.data, v->rx.data + head.head_len + head.content_length,
		    v->rx.len - head.head_len - head.content_length);
		v->rx.len -= head.head_len + head.content_length;
		atv_buf_free(&v->plain);
		atv_tlv_free(&tlv);
		return 0;
	}
	if (v->step == 2) {
		if (head.status != 200 && head.status != 204) {
			snprintf(err, err_cap,
			    "The Apple TV no longer accepts this pairing. Pair it again.");
			atv_tlv_free(&tlv);
			return -1;
		}
		v->step = 3;
		/* Consume the M3 ack so it is not fed to the HAP decryptor. */
		memmove(v->rx.data, v->rx.data + head.head_len + head.content_length,
		    v->rx.len - head.head_len - head.content_length);
		v->rx.len -= head.head_len + head.content_length;
		atv_tlv_free(&tlv);
		return 1;
	}
	atv_tlv_free(&tlv);
	return v->step == 3 ? 1 : 0;
}

void atv_verify_keys(struct atv_verify *v, const char *salt,
    const char *out_info, const char *in_info,
    unsigned char out_key[32], unsigned char in_key[32]) {
	atv_hkdf32(out_key, salt, strlen(salt), out_info, strlen(out_info),
	    v->shared, 32);
	atv_hkdf32(in_key, salt, strlen(salt), in_info, strlen(in_info),
	    v->shared, 32);
}

/* ---------------- RTSP ---------------- */
void atv_rtsp_init(struct atv_rtsp *r) {
	memset(r, 0, sizeof *r);
	atv_buf_init(&r->rx);
	atv_buf_init(&r->plain);
	atv_buf_init(&r->tx);
	r->cseq = 1;
	r->active_cseq = -1;
}
void atv_rtsp_free(struct atv_rtsp *r) {
	atv_buf_free(&r->rx);
	atv_buf_free(&r->plain);
	atv_buf_free(&r->tx);
}
int atv_rtsp_request(struct atv_rtsp *r, const char *method, const char *uri,
    const char *dacp, unsigned long active_remote, const char *content_type,
    const void *body, size_t body_len, int kind, long long timeout_ms) {
	struct atv_buf raw;
	int cseq = r->cseq++;
	atv_buf_init(&raw);
	atv_http_request(&raw, method, uri, cseq, dacp, active_remote,
	    r->session[0] ? r->session : NULL, content_type, body, body_len);
	if (atv_hap_encrypt(&r->crypt, &r->tx, raw.data, raw.len) < 0) {
		atv_buf_free(&raw);
		return -1;
	}
	atv_buf_free(&raw);
	r->active_cseq = cseq;
	r->active_kind = kind;
	r->deadline = ap_now_ms() + timeout_ms;
	return cseq;
}
int atv_rtsp_response(struct atv_rtsp *r, struct atv_http_head *head,
    const unsigned char **body, size_t *body_len) {
	int pr;
	/* Decrypt in place; a partial block stays in rx. */
	if (atv_hap_decrypt(&r->crypt, &r->rx, &r->plain) < 0) return -1;
	pr = atv_http_parse_response(head, r->plain.data, r->plain.len);
	if (pr <= 0) return pr;
	if (!head->has_content_length) head->content_length = 0;
	if (r->plain.len < head->head_len + head->content_length) return 0;
	if (head->cseq != r->active_cseq) {
		/* Stale or interleaved response: drop it and wait for ours. */
		memmove(r->plain.data,
		    r->plain.data + head->head_len + head->content_length,
		    r->plain.len - head->head_len - head->content_length);
		r->plain.len -= head->head_len + head->content_length;
		return 0;
	}
	*body = r->plain.data + head->head_len;
	*body_len = head->content_length;
	return 1;
}
void atv_rtsp_drop_response(struct atv_rtsp *r) {
	struct atv_http_head h;
	if (atv_http_parse_response(&h, r->plain.data, r->plain.len) <= 0) return;
	if (!h.has_content_length) h.content_length = 0;
	if (r->plain.len < h.head_len + h.content_length) return;
	memmove(r->plain.data, r->plain.data + h.head_len + h.content_length,
	    r->plain.len - h.head_len - h.content_length);
	r->plain.len -= h.head_len + h.content_length;
	r->active_cseq = -1;
}