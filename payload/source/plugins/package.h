#ifndef PLUGINS_PACKAGE_H
#define PLUGINS_PACKAGE_H

#define PLUGIN_PACKAGE_MAX (256 * 1024)
#define PLUGIN_MANIFEST_MAX (16 * 1024)

int plugin_package_main(int argc, char **argv, const char *root, int memory_ok);
void plugin_package_set_legacy_dir(const char *dir);
int plugin_package_installed(const char *root, const char *plugin_id);

#endif
