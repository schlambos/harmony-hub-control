/*
 * worker_ws.h — Non-blocking RFC 6455 WebSocket client (ws & wss) registered
 * onto worker_watch_fd() for Melodious plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef WORKER_SDK_WS_H
#define WORKER_SDK_WS_H

#include <stddef.h>
#include <stdint.h>

#include "worker_runtime.h"
#include "worker_tls.h"

#define WORKER_WS_RX_INIT 16384
#define WORKER_WS_RX_MAX (128 * 1024)
#define WORKER_WS_RX_BUF_MAX (WORKER_WS_RX_MAX * 2)
#define WORKER_WS_TX_MAX 16384

typedef void (*worker_ws_up_cb)(void *owner);
typedef void (*worker_ws_text_cb)(void *owner, const char *text, size_t len);
typedef void (*worker_ws_close_cb)(void *owner, const char *why);

struct worker_ws {
	struct worker_ctx *ctx;
	int fd;
	int use_tls;
	int connecting;
	int transport_up;
	int ws_up;
	int64_t started;
	int64_t last_rx;
	int64_t last_ping;

	struct worker_tls tls;
	char expected_accept[32];

	unsigned char tx[WORKER_WS_TX_MAX];
	size_t txn;

	unsigned char *rx;
	size_t rxn;
	size_t rxcap;

	unsigned char *frag;
	size_t fragn;
	size_t fragcap;
	int frag_op;
	uint64_t skip;

	char error[128];

	worker_ws_up_cb on_up;
	worker_ws_text_cb on_text;
	worker_ws_close_cb on_close;
	void *owner;
};

int worker_ws_open(struct worker_ws *ws, struct worker_ctx *ctx,
                   const char *host, int port, const char *path, int use_tls,
                   worker_ws_up_cb on_up, worker_ws_text_cb on_text,
                   worker_ws_close_cb on_close, void *owner);
void worker_ws_close(struct worker_ws *ws, const char *why);
int worker_ws_send_text(struct worker_ws *ws, const char *text, size_t len);
int worker_ws_send_ping(struct worker_ws *ws, const void *payload, size_t len);

#endif
