// <wtl> project: wtlwireless | file: tools/mtkwifi/mtktext.h | author: watchthelight </wtl>
// SPDX-License-Identifier: ISC
// Network names on the terminal and in JSON. A name is up to 32 bytes and most of the time UTF-8, so valid UTF-8 goes through
// as it is; control characters and bytes that are not valid UTF-8 do not. Plain C, no CoreFoundation, so a host test can
// include it (tests/tools/utf8_test.c).
#ifndef MTKTEXT_H
#define MTKTEXT_H

#include <stddef.h>
#include <stdio.h>

// Length of the valid UTF-8 sequence at s[0..len), 0 if there is none (overlong forms, surrogates, above U+10FFFF and
// truncated sequences are all invalid).
static inline int mtk_utf8_len(const unsigned char *s, size_t len) {
    if (!len) return 0;
    unsigned char c = s[0];
    if (c < 0x80) return 1;
    int n = 0;
    unsigned cp = 0;
    if (c >= 0xc2 && c <= 0xdf) { n = 2; cp = c & 0x1f; }
    else if (c >= 0xe0 && c <= 0xef) { n = 3; cp = c & 0x0f; }
    else if (c >= 0xf0 && c <= 0xf4) { n = 4; cp = c & 0x07; }
    else return 0;
    if ((size_t)n > len) return 0;
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xc0) != 0x80) return 0;
        cp = (cp << 6) | (s[i] & 0x3f);
    }
    if (n == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) return 0;
    if (n == 4 && (cp < 0x10000 || cp > 0x10ffff)) return 0;
    return n;
}

// Name for the terminal: valid UTF-8 as is, anything else as '?'. Returns the number of characters written (for padding).
static inline int mtk_fprint_ssid(FILE *f, const char *s, size_t len) {
    const unsigned char *u = (const unsigned char *)s;
    int cols = 0;
    for (size_t i = 0; i < len;) {
        int n = mtk_utf8_len(u + i, len - i);
        if (n == 1 && (u[i] < 0x20 || u[i] == 0x7f)) n = 0;
        if (!n) { fputc('?', f); i++; }
        else { fwrite(u + i, 1, (size_t)n, f); i += (size_t)n; }
        cols++;
    }
    return cols;
}

// Name as a JSON string: valid UTF-8 as is, quote and backslash escaped, control characters as \u00XX, bytes that are not
// valid UTF-8 as \ufffd.
static inline void mtk_fprint_json_str(FILE *f, const char *s, size_t len) {
    const unsigned char *u = (const unsigned char *)s;
    fputc('"', f);
    for (size_t i = 0; i < len;) {
        int n = mtk_utf8_len(u + i, len - i);
        if (!n) { fputs("\\ufffd", f); i++; continue; }
        if (n == 1) {
            if (u[i] == '"' || u[i] == '\\') { fputc('\\', f); fputc(u[i], f); }
            else if (u[i] < 0x20 || u[i] == 0x7f) fprintf(f, "\\u%04x", u[i]);
            else fputc(u[i], f);
        } else {
            fwrite(u + i, 1, (size_t)n, f);
        }
        i += (size_t)n;
    }
    fputc('"', f);
}

#endif
