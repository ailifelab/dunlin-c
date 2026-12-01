#ifndef DUNLIN_DESKTOP_WEB_HTML_H
#define DUNLIN_DESKTOP_WEB_HTML_H

#include <stddef.h>

enum { DC_WEB_BODY_LIMIT = 100000 };

/* Render a borrowed UTF-8 HTML body without loading external resources.
 * The optional borrowed source URL resolves relative links.
 * Output is bounded by limit and owned by the caller (free). NULL means
 * conversion failed. truncated is set when a rendering limit omits content. */
char *dc_web_html_markdown(const char *html, const char *source_url, size_t limit, int *truncated);

#endif
