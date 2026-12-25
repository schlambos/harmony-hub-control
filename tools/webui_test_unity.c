/* Test-only unity include shim for host C harnesses that override path or
 * allocator macros before including the webui sources. Production builds
 * compile payload/source/webui/SOURCES as separate translation units. */
#include "../payload/source/webui/config_paths.h"
#include "../payload/source/common/hub_io.c"
#include "../payload/source/common/hub_ltcp_wire.c"
#include "../payload/source/common/hub_http_parse.c"
#include "../payload/source/webui/assets.c"
#include "../payload/source/webui/hub_ltcp.c"
#include "../payload/source/webui/hub_hbus.c"
#include "../payload/source/webui/hub_broker.c"
#include "../payload/source/webui/sysread.c"
#include "../payload/source/webui/io.c"
#include "../payload/source/webui/proc.c"
#include "../payload/source/webui/http.c"
#include "../payload/source/webui/auth.c"
#include "../payload/source/webui/json.c"
#include "../payload/source/webui/semjson.c"
#include "../payload/source/plugins/wire.c"
#include "../payload/source/plugins/proto.c"
#include "../payload/source/plugins/store.c"
#include "../payload/source/webui/engine.c"
#include "../payload/source/webui/wol.c"
#include "../payload/source/webui/routes_tv_lan.c"
#include "../payload/source/webui/routes_plugins.c"
#include "../payload/source/webui/routes_plugin_devices.c"
#include "../payload/source/webui/routes_activities.c"
#include "../payload/source/webui/routes_ir.c"
#include "../payload/source/webui/routes_catalog.c"
#include "../payload/source/webui/routes_pairing.c"
#include "../payload/source/webui/sysconfig.c"
#include "../payload/source/webui/html_legacy.c"
#include "../payload/source/webui/routes_backup.c"
#include "../payload/source/webui/routes_remotes.c"
#include "../payload/source/webui/remote_diag.c"
#include "../payload/source/webui/routes_remote_diag.c"
#include "../payload/source/webui/routes_network.c"
#ifdef BT_WEBHOOK_TEST_HOOKS
#define ensure_bt_address_connection test_ensure_bt_address_connection
#endif
#include "../payload/source/webui/routes_bt.c"
#ifdef BT_WEBHOOK_TEST_HOOKS
#undef ensure_bt_address_connection
#endif
#include "../payload/source/webui/routes_ble.c"
#include "../payload/source/webui/main.c"
