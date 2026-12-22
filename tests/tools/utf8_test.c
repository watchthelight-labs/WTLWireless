// <wtl> project: wtlwireless | file: tests/tools/utf8_test.c | author: watchthelight </wtl>
// Host test for tools/mtkwifi/mtktext.h: how network names are printed on the terminal and in JSON.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../tools/mtkwifi/mtktext.h"

static int fails;

static void check(int ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

// run f on a temporary file and return what it wrote
static char *capture(int json, const char *s, size_t len, int *cols) {
    FILE *f = tmpfile();
    if (!f) { perror("tmpfile"); exit(2); }
    int c = 0;
    if (json) mtk_fprint_json_str(f, s, len); else c = mtk_fprint_ssid(f, s, len);
    if (cols) *cols = c;
    long n = ftell(f);
    rewind(f);
    char *out = calloc((size_t)n + 1, 1);
    if (fread(out, 1, (size_t)n, f) != (size_t)n) exit(2);
    fclose(f);
    return out;
}

static void expect(int json, const char *in, size_t len, const char *want, const char *what) {
    char *got = capture(json, in, len, NULL);
    int ok = !strcmp(got, want);
    if (!ok) printf("     got  '%s'\n     want '%s'\n", got, want);
    check(ok, what);
    free(got);
}

#define S(x) x, sizeof(x) - 1

int main(void) {
    // good cases: plain ASCII is unchanged either way
    expect(0, S("Home WiFi 5G"), "Home WiFi 5G", "text: ascii name unchanged");
    expect(1, S("Home WiFi 5G"), "\"Home WiFi 5G\"", "json: ascii name unchanged");
    expect(1, S("a\"b\\c"), "\"a\\\"b\\\\c\"", "json: quote and backslash escaped");
    // UTF-8 goes through (before: \u00c3\u00a9 and ??)
    expect(0, S("Caf\xc3\xa9"), "Caf\xc3\xa9", "text: e acute printed as UTF-8");
    expect(1, S("Caf\xc3\xa9"), "\"Caf\xc3\xa9\"", "json: e acute printed as UTF-8, not \\u00c3\\u00a9");
    expect(1, S("\xe3\x82\xab\xe3\x83\x95\xe3\x82\xa7"), "\"\xe3\x82\xab\xe3\x83\x95\xe3\x82\xa7\"", "json: three-byte characters");
    expect(1, S("x\xf0\x9f\x93\xb6y"), "\"x\xf0\x9f\x93\xb6y\"", "json: four-byte character");
    {
        int cols = 0;
        char *g = capture(0, S("Caf\xc3\xa9"), &cols);
        check(cols == 4, "text: width counts characters (for the list column), not bytes");
        free(g);
    }
    // not UTF-8: still never raw
    expect(0, S("a\xe9z"), "a?z", "text: lone Latin-1 byte shown as ?");
    expect(1, S("a\xe9z"), "\"a\\ufffdz\"", "json: lone Latin-1 byte becomes \\ufffd");
    expect(0, S("a\xc3"), "a?", "text: sequence cut off at the end of the name");
    expect(1, S("\xc0\xaf"), "\"\\ufffd\\ufffd\"", "json: overlong slash is refused");
    expect(1, S("\xed\xa0\x80"), "\"\\ufffd\\ufffd\\ufffd\"", "json: surrogate is refused");
    expect(1, S("\xf4\x90\x80\x80"), "\"\\ufffd\\ufffd\\ufffd\\ufffd\"", "json: above U+10FFFF is refused");
    // control characters stay escaped
    expect(0, S("a\nb\x1b[0m"), "a?b?[0m", "text: newline and escape do not reach the terminal");
    expect(1, S("a\nb\x7f"), "\"a\\u000ab\\u007f\"", "json: control characters escaped");
    expect(0, "", 0, "", "text: empty name");
    expect(1, "", 0, "\"\"", "json: empty name");
    if (fails) { printf("%d checks failed\n", fails); return 1; }
    puts("utf8 tests: all checks passed");
    return 0;
}
