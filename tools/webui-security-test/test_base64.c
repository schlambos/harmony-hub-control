/* [C] base64_decode_text must decode without undefined behaviour.
 *
 * The accumulator used to be a signed int left-shifted six bits per
 * character, which overflows after six base64 characters (36 bits) -- i.e. on
 * every real Authorization header and every base64 data: URL. tools/fuzz
 * found it; this test pins the fix and is built with UBSan fully on, so the
 * old code fails here and the new code passes.
 *
 *   cc -std=gnu99 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
 *      -I payload/source -I payload/source/webui \
 *      -o test_base64 tools/webui-security-test/test_base64.c \
 *      payload/source/webui/auth.c payload/source/webui/http.c \
 *      payload/source/webui/io.c payload/source/webui/json.c \
 *      tools/fuzz/fuzz_stubs.c && ./test_base64
 */
#include <stdio.h>
#include <string.h>

#include "auth.h"
#include "config_paths.h"

static int failures;

static void expect(const char *what, int got, int want) {
    if (got != want) {
        printf("FAIL %s: got %d, want %d\n", what, got, want);
        failures++;
    }
}

static void expect_text(const char *what, const char *in, const char *want) {
    char out[256];
    int n = base64_decode_text(in, out, sizeof(out));
    if (n < 0 || strcmp(out, want) != 0) {
        printf("FAIL %s: decoded %d bytes %s, want %s\n", what, n, out, want);
        failures++;
    }
}

/* The two reproducers tools/fuzz moved out of crashes-open/ into the corpus.
 * Both are here verbatim: a Basic header and a base64 PNG data URL, each long
 * enough to push a signed accumulator past its sign bit. */
static const char BASIC_REPRO[] = "YWRtaW46c2VjcmV0";
static const char PNG_REPRO[] = "iVBORw0KGgo=";

int main(void) {
    char out[256];

    /* Plain round trips, short and long. */
    expect_text("admin:secret", BASIC_REPRO, "admin:secret");
    expect_text("png header", PNG_REPRO, "\x89PNG\r\n\x1a\n");

    /* The lengths that used to be undefined: 6 characters is 36 bits, which
       does not fit a signed 32-bit int shifted left. */
    expect_text("six chars", "QUJDREVG", "ABCDEF");
    expect_text("twelve chars", "QUJDREVGR0hJSktM", "ABCDEFGHIJKL");
    expect_text("long input", "YWJjZGVmZ2hpamtsbW5vcHFyc3R1dnd4eXo", "abcdefghijklmnopqrstuvwxyz");

    /* A 256-character input: the accumulator used to run 1,536 bits deep. */
    {
        char in[257], want[193];
        size_t i;
        for (i = 0; i < 192; i++) {
            in[i * 4 / 3] = 0;
            want[i] = (char)('A' + (i % 26));
        }
        for (i = 0; i < 192; i++) in[(i * 4) / 3] = 0;
        /* "QUJD" * 64 decodes to "ABC" * 64. */
        for (i = 0; i < 64; i++) memcpy(in + i * 4, "QUJD", 4);
        in[256] = 0;
        memset(want, 0, sizeof(want));
        for (i = 0; i < 64; i++) memcpy(want + i * 3, "ABC", 3);
        want[192] = 0;
        {
            int n = base64_decode_text(in, out, sizeof(out));
            if (n != 192 || strcmp(out, want) != 0) {
                printf("FAIL 256-character input: got %d bytes, want 192\n", n);
                failures++;
            }
        }
    }

    /* Rejections still reject. */
    expect("empty input", base64_decode_text("", out, sizeof(out)), 0);
    expect("bad character", base64_decode_text("YWJj!", out, sizeof(out)), -1);
    expect("zero-length output", base64_decode_text("QUJD", out, 0), -1);
    expect("output overflow", base64_decode_text("QUJDREVG", out, 4), -1);
    expect("padding stops", base64_decode_text("QUJD=REVG", out, sizeof(out)), 3);

    /* Whitespace inside a line is skipped; CR/LF ends the value, which is how
       a header value arrives. */
    expect_text("embedded space", "QUJD REVG", "ABCDEF");
    expect_text("embedded tab", "QUJD\tREVG", "ABCDEF");
    expect("stops at CR", base64_decode_text("QUJD\rREVG", out, sizeof(out)), 3);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("base64: all checks passed\n");
    return 0;
}
