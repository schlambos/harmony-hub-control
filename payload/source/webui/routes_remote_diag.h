#ifndef WEBUI_ROUTES_REMOTE_DIAG_H
#define WEBUI_ROUTES_REMOTE_DIAG_H

#include "config_paths.h"

/* What the capture is doing, from its lock and its state file. */
struct remote_diag_capture {
    int running;          /* the capture process holds its lock */
    char result[16];      /* idle, running, stopped, timeout, done, capped or error */
    long started;         /* unix seconds, 0 when none ran */
    long ended;
    int marker;           /* the capture found where its own start was in the log */
    long bytes;           /* size of the capture file */
};

/* 0: started. 1: one is already running and restart was not asked for.
   -1: it could not be started. With restart, a running capture is stopped
   cleanly first and the file is replaced. */
int remote_diag_capture_start(int restart);
/* 0: nothing is running any more. -1: the capture would not stop. */
int remote_diag_capture_stop(void);
void remote_diag_capture_status(struct remote_diag_capture *c);

void render_remote_diag_json(int fd, const struct request *req);
void render_remote_diag_set_json(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_REMOTE_DIAG_H */
