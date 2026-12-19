#ifndef PLUGINS_FETCH_H
#define PLUGINS_FETCH_H

/* plugin-service --fetch URL SHA256 SIZE: download the package from the plugin
 * repository into RAM staging, check its size and SHA-256, then install it as
 * --install does. Nothing reaches flash before that passes. */
int plugin_fetch_main(int argc, char **argv, const char *root, int memory_ok);

#endif
