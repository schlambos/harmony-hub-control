#ifndef PLUGINS_STORE_H
#define PLUGINS_STORE_H

#include "wire.h"

#define PLUGIN_WORKERS 8
#define PLUGIN_SETTINGS_MAX 2048
#define PLUGIN_INSTALL_LOCK "/var/volatile/melodious-plugin-install.lock"

int plugin_runtime_dir(const char *path);
int plugin_read_record(const char *root, unsigned index, char *id,
                       unsigned *generation, unsigned *previous);
int plugin_read_settings(const char *root, const char *plugin, const char *device,
                         const char *revision, char *settings);
int plugin_stage_settings(const char *root, const char *plugin, const char *device,
                          const char *revision, const char *settings, size_t len);
void plugin_clean_settings(const char *root, const char *plugin, const char *device,
                           const char *keep, const char *previous);
void plugin_discard_settings(const char *root, const char *plugin, const char *device,
                              const char *revision);

#endif
