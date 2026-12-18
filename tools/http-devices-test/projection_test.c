/* HTTP manifest through the production settings normalizer and projection.
 * The included row-command harness supplies only host stubs and test helpers. */
#define main row_commands_fixture_main
#include "../plugins/row_commands_test.c"
#undef main

int main(void)
{
    size_t len = 0;
    char *text = read_fixture("payload/plugins/com.melodious.http/manifest.json", &len);
    check("HTTP manifest read", text != NULL);
    if (!text) return 2;
    check("HTTP manifest validates", valid_manifest(text, len));
    struct semantic_json_doc manifest;
    check("HTTP manifest parses", parse_manifest(&manifest, text, len));

    const char *body =
        "{\"values\":{"
        "\"host\":\"192.168.1.100\",\"port\":80.0,"
        "\"poweronmethod\":\"get\",\"poweronpath\":\"/on\","
        "\"poweroffmethod\":\"get\",\"poweroffpath\":\"/off\","
        "\"commands\":["
        "{\"label\":\"Subwoofer JSON\",\"slot\":\"cmd2\",\"method\":\"post\","
        "\"path\":\"/power\",\"contenttype\":\"application/json\","
        "\"body\":\"{\\\"on\\\":true}\"},"
        "{\"label\":\"\",\"slot\":\"cmd1\",\"method\":\"get\",\"path\":\"/unused\"}"
        "]}}";
    struct projection result = project(&manifest, "httpdevice", body);
    check("HTTP settings normalize and project", result.error == NULL);
    if (!result.error) {
        check("two fixed commands and one used custom slot", command_count(result.json) == 3);
        check("fixed Power On", command_is(result.json, 0, "Power On", "poweron", 0));
        check("fixed Power Off", command_is(result.json, 1, "Power Off", "poweroff", 0));
        check("user label and stable cmd2 identity",
              command_is(result.json, 2, "Subwoofer JSON", "cmd2", 1));
        check("empty-label cmd1 is omitted", !strstr(result.json, "cmd1"));
        check("discrete power uses fixed labels",
              strstr(result.json,
                     "\"power\":{\"mode\":\"discrete\",\"on\":\"Power On\",\"off\":\"Power Off\"}") != NULL);
        printf("HTTP projection: %s\n", result.json);
    } else {
        printf("HTTP projection error: %s\n", result.error);
    }
    projection_done(&result);
    free(manifest.nodes);
    free(text);
    printf("HTTP projection checks: %d, failures: %d\n", checks, failures);
    return failures ? 1 : 0;
}
