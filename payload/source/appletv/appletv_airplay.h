/*
 * AirPlay HAP pairing and shared credential types for the Apple TV plugin.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef APPLETV_AIRPLAY_H
#define APPLETV_AIRPLAY_H

#include <stddef.h>
#include <stdint.h>
#include "appletv_proto.h"

struct atv_creds {
	unsigned char ltpk[32];
	unsigned char ltsk_seed[32];
	unsigned char ltsk[64]; /* expanded, for signing; derived on load */
	unsigned char atv_id[64];
	size_t atv_id_len;
	unsigned char client_id[64];
	size_t client_id_len;
};

/* Persistent HAP AirPlay pairing over one control TCP connection, driven
 * without blocking. begin() connects and queues /pair-pin-start (with
 * X-Apple-Client-Name); atv_pair_tick() then runs M1/M2 and returns 1 when
 * the TV shows the PIN. finish() takes the PIN; atv_pair_tick() then does
 * the SRP math and M3-M6 and returns 1 with the long-term credentials in
 * creds. Each tick spends at most slice_ms on math and never waits on the
 * socket. */
struct atv_pair {
	int fd;
	struct atv_buf rx;
	struct atv_buf tx;
	struct atv_srp srp;
	unsigned char a_private[64];
	unsigned char a_public[ATV_SRP_NBYTES];
	unsigned char salt[64];
	size_t salt_len;
	unsigned char server_B[ATV_SRP_NBYTES];
	char host[40];
	int port;
	int m2_done;
	int step;
	int math;
	long long deadline;
	char client_name[80];
	char display_name[80];
	char pin[16];
	unsigned char session_key[32];
	struct atv_creds creds;
};
void atv_pair_init(struct atv_pair *p);
void atv_pair_close(struct atv_pair *p);
int atv_pair_begin(struct atv_pair *p, const char *host, int port,
    const char *client_name, char *err, size_t err_cap);
int atv_pair_finish(struct atv_pair *p, const char *pin,
    const char *display_name, char *err, size_t err_cap);
/* Returns 1 when the current phase is done, 0 in progress, -1 failed. */
int atv_pair_tick(struct atv_pair *p, int slice_ms, char *err, size_t err_cap);
/* Poll events that would let the next tick make progress (0: nothing). */
short atv_pair_events(const struct atv_pair *p);

/* Non-blocking Pair-Verify on an established control connection. The
 * caller feeds encrypted bytes through rx/tx; on success the HAP control
 * keys and the X25519 shared secret are available for channel keys. */
struct atv_verify {
	int step; /* 0 idle, 1 M1 sent/await, 2 M3 sent/await, 3 done */
	struct atv_buf rx, tx;
	struct atv_buf plain;
	struct atv_hap_crypt crypt;
	unsigned char private_key[32];
	unsigned char public_key[32];
	unsigned char shared[32];
	unsigned char peer_public[32];
	char error[96];
};
void atv_verify_init(struct atv_verify *v);
void atv_verify_free(struct atv_verify *v);
/* Starts M1; call atv_verify_tick after socket readable/writable. */
int atv_verify_start(struct atv_verify *v, const struct atv_creds *creds,
    char *err, size_t err_cap);
/* Returns 1 complete, 0 in progress, -1 failed (err filled). */
int atv_verify_tick(struct atv_verify *v, const struct atv_creds *creds,
    char *err, size_t err_cap);
void atv_verify_keys(struct atv_verify *v, const char *salt,
    const char *out_info, const char *in_info,
    unsigned char out_key[32], unsigned char in_key[32]);

/* RTSP over a HAP-encrypted control channel. */
struct atv_rtsp {
	struct atv_buf rx;      /* ciphertext from socket */
	struct atv_buf plain;   /* decrypted bytes */
	struct atv_buf tx;      /* encrypted bytes to socket */
	struct atv_hap_crypt crypt;
	int cseq;
	int active_cseq;
	int active_kind;
	long long deadline;
	char session[48];
};
void atv_rtsp_init(struct atv_rtsp *r);
void atv_rtsp_free(struct atv_rtsp *r);
/* Build and encrypt one RTSP request. Returns cseq or -1. */
int atv_rtsp_request(struct atv_rtsp *r, const char *method, const char *uri,
    const char *dacp, unsigned long active_remote, const char *content_type,
    const void *body, size_t body_len, int kind, long long timeout_ms);
/* Decrypts available ciphertext and extracts one complete response.
 * Returns 1 when a response matched active_cseq (status/body in out),
 * 0 when more is needed, -1 on protocol error. */
int atv_rtsp_response(struct atv_rtsp *r, struct atv_http_head *head,
    const unsigned char **body, size_t *body_len);
void atv_rtsp_drop_response(struct atv_rtsp *r);

#endif
