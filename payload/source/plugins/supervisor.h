#ifndef PLUGINS_SUPERVISOR_H
#define PLUGINS_SUPERVISOR_H

#include <signal.h>

extern volatile sig_atomic_t plugin_stopping;
void plugin_supervise(int commands, const char *root, const char *status_path);
void plugin_supervise_ex(int commands, const char *root, const char *status_path, int notify_fd);
int plugin_probe(const char *jail);

#endif
