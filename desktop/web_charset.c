#include "web_charset.h"
#include "dunlin/compact/agent.h"
#include <errno.h>
#include <iconv.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *decoder_name(const char *charset) {
    static const char *const windows_latin[] = {
        "iso-8859-1", "iso8859-1", "iso_8859-1", "latin1", "l1", "us-ascii",
        "ascii", "cp819", "ibm819", "windows-1252", "cp1252", NULL
    };
    if (!*charset || !strcasecmp(charset, "utf8")) return "UTF-8";
    for (const char *const *alias = windows_latin; *alias; ++alias)
        if (!strcasecmp(charset, *alias)) return "WINDOWS-1252";
    if (!strcasecmp(charset, "utf-16")) return "UTF-16LE";
    return charset;
}

char *dc_web_decode_text(char *bytes, size_t size, const char *charset, size_t limit, int *truncated) {
    if (limit == SIZE_MAX || !bytes || !charset) return NULL;
    /* No iconv modifiers are accepted. HTTP charset parsing also validates
     * labels before passing them to the desktop. */
    if (strspn(charset, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") != strlen(charset))
        return NULL;
    const char *name = decoder_name(charset);
    if (!strcasecmp(charset, "utf-16") && size >= 2 &&
        (unsigned char)bytes[0] == 0xfe && (unsigned char)bytes[1] == 0xff)
        name = "UTF-16BE";
    iconv_t decoder = iconv_open("UTF-8", name);
    if (decoder == (iconv_t)-1) return NULL;
    char *text = malloc(limit + 1);
    if (!text) {
        iconv_close(decoder);
        return NULL;
    }
    char *output = text;
    size_t remaining = limit;
    size_t status = iconv(decoder, &bytes, &size, &output, &remaining);
    int failure = status == (size_t)-1 ? errno : 0;
    iconv_close(decoder);
    size_t used = limit - remaining;
    if ((failure && failure != E2BIG && !(failure == EINVAL && *truncated)) ||
        !ah_utf8_text(text, used)) {
        free(text);
        return NULL;
    }
    if (failure) *truncated = 1;
    if (used >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) {
        used -= 3;
        memmove(text, text + 3, used);
    }
    text[used] = '\0';
    return text;
}
