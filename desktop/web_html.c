#include "web_html.h"

#include <libxml/HTMLparser.h>
#include <libxml/uri.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    char *text;
    const char *source_url;
    size_t used, limit, indent, item_start, hard_breaks;
    int truncated, space, newline, table_cell, in_link;
} projection;

static const char table_line_break[] = "  <br>";

static int whitespace(char c) {
    return c && strchr(" \t\n\r\f", c) != NULL;
}

static int equal_token(const char *start, const char *end, const char *word) {
    while (start < end && whitespace(*start)) ++start;
    while (end > start && whitespace(end[-1])) --end;
    size_t length = (size_t)(end - start);
    return length == strlen(word) && !strncasecmp(start, word, length);
}

static int hidden_style(const char *style) {
    for (const char *part = style; part && *part;) {
        const char *end = part + strcspn(part, ";");
        const char *colon = memchr(part, ':', (size_t)(end - part));
        if (colon) {
            const char *value = colon + 1;
            const char *suffix = memchr(value, '!', (size_t)(end - value));
            const char *stop = suffix && equal_token(suffix + 1, end, "important") ? suffix : end;
            if ((equal_token(part, colon, "display") && equal_token(value, stop, "none")) ||
                (equal_token(part, colon, "visibility") &&
                 (equal_token(value, stop, "hidden") || equal_token(value, stop, "collapse"))))
                return 1;
        }
        part = *end ? end + 1 : end;
    }
    return 0;
}

static int listed(const char *tag, const char *const *names) {
    for (; *names; ++names)
        if (!strcmp(tag, *names)) return 1;
    return 0;
}

static int hidden(xmlNodePtr node) {
    static const char *const skip[] = {
        "title", "base", "meta", "link", "script", "style", "template",
        "noscript", "iframe", "object", "embed", "svg", NULL
    };
    if (listed((const char *)node->name, skip) || xmlHasProp(node, BAD_CAST "hidden")) return 1;
    xmlChar *aria = xmlGetProp(node, BAD_CAST "aria-hidden");
    int omitted = aria && equal_token((const char *)aria, (const char *)aria + xmlStrlen(aria), "true");
    xmlFree(aria);
    if (omitted) return 1;
    xmlChar *style = xmlGetProp(node, BAD_CAST "style");
    omitted = hidden_style((const char *)style);
    xmlFree(style);
    return omitted;
}

static void append(projection *out, const char *p, size_t n) {
    if (out->truncated) return;
    if (n > out->limit - out->used) {
        out->truncated = 1;
        return;
    }
    memcpy(out->text + out->used, p, n);
    out->used += n;
}

static void line_break(projection *out) {
    if (out->table_cell) {
        out->space = out->used != 0 && !out->hard_breaks;
        return;
    }
    out->space = 0;
    if (!out->newline && !out->hard_breaks && out->used &&
        (!out->indent || out->used != out->item_start))
        out->newline = 1;
}

static void paragraph_break(projection *out) {
    line_break(out);
    if (!out->table_cell && (out->newline || out->hard_breaks)) out->newline = 2;
}

static void hard_break(projection *out) {
    if (!out->newline && out->used && (!out->indent || out->used != out->item_start)) {
        out->space = 0;
        ++out->hard_breaks;
    }
}

static void spaces(projection *out, size_t count) {
    if (out->truncated) return;
    if (count > out->limit - out->used) {
        out->truncated = 1;
        return;
    }
    memset(out->text + out->used, ' ', count);
    out->used += count;
}

static size_t break_width(const projection *out) {
    if (out->table_cell) return out->hard_breaks * (sizeof table_line_break - 1);
    if (out->hard_breaks)
        return out->hard_breaks * (3 + out->indent) + (out->newline == 2);
    return out->newline ? (size_t)out->newline + out->indent : 0;
}

static void flush_break(projection *out) {
    if (out->hard_breaks) {
        if (break_width(out) > out->limit - out->used) {
            out->truncated = 1;
            return;
        }
        if (out->table_cell) {
            for (; out->hard_breaks; --out->hard_breaks)
                append(out, table_line_break, sizeof table_line_break - 1);
            return;
        }
        while (out->hard_breaks) {
            append(out, "  \n", 3);
            if (--out->hard_breaks) spaces(out, out->indent);
        }
        if (out->newline == 2) append(out, "\n", 1);
        spaces(out, out->indent);
        out->newline = 0;
    } else if (out->newline) {
        append(out, "\n\n", (size_t)out->newline);
        spaces(out, out->indent);
        out->newline = 0;
    }
}

static void flush_separator(projection *out) {
    flush_break(out);
    if (out->space) {
        append(out, " ", 1);
        out->space = 0;
    }
}

static void literal(projection *out, const char *p) {
    while (p && *p && !out->truncated) {
        unsigned char ch = (unsigned char)*p;
        if (whitespace((char)ch)) {
            if (out->used && !out->newline && !out->hard_breaks &&
                (!out->indent || out->used != out->item_start))
                out->space = 1;
            ++p;
            continue;
        }
        flush_separator(out);
        size_t width = ch < 0x80 ? 1 : ch < 0xe0 ? 2 : ch < 0xf0 ? 3 : 4;
        if (ch < 0x20 || ch == 0x7f) {
            ++p;
            continue;
        }
        if (ch == '<') append(out, "&lt;", 4);
        else if (ch == '>') append(out, "&gt;", 4);
        else if (ch == '&') append(out, "&amp;", 5);
        else if (width == 1 && strchr("\\`*_~[]!#|", ch)) {
            char escaped[] = {'\\', (char)ch};
            append(out, escaped, sizeof escaped);
        } else append(out, p, width);
        p += width;
    }
}

static void render(projection *out, xmlNodePtr node, unsigned depth);

static void insert(projection *out, size_t start, const char *text, size_t width) {
    memmove(out->text + start + width, out->text + start, out->used - start);
    memcpy(out->text + start, text, width);
    out->used += width;
}

static int absolute_web_url(const char *url) {
    return !strncasecmp(url, "https://", 8) || !strncasecmp(url, "http://", 7);
}

static xmlChar *link_target(xmlNodePtr anchor, const char *source_url) {
    xmlChar *href = xmlGetProp(anchor, BAD_CAST "href");
    if (!href || !*href || xmlStrlen(href) > 4096) {
        xmlFree(href);
        return NULL;
    }
    xmlChar *target = href;
    if (!absolute_web_url((const char *)href) && source_url) {
        target = xmlBuildURI(href, BAD_CAST source_url);
        xmlFree(href);
    }
    xmlURI *uri = target && absolute_web_url((const char *)target)
        ? xmlParseURI((const char *)target) : NULL;
    int valid = uri && uri->server && *uri->server && !uri->user && xmlStrlen(target) <= 4096 &&
        !strpbrk((const char *)target, "<>\\|\r\n\t `");
    if (uri) xmlFreeURI(uri);
    if (valid) return target;
    xmlFree(target);
    return NULL;
}

/* Keep the destination if an optional title would exceed the budget. */
static int append_link_title(projection *out, xmlNodePtr anchor) {
    xmlChar *attribute = xmlGetProp(anchor, BAD_CAST "title");
    const xmlChar *p = attribute;
    while (p && *p && (*p <= ' ' || *p == 0x7f)) ++p;
    if (!p || !*p) {
        xmlFree(attribute);
        return 0;
    }

    projection title = *out;
    --title.limit; /* Reserve the link's closing parenthesis. */
    append(&title, " \"", 2);
    int separator = 0;
    for (; *p && !title.truncated; ++p) {
        if (*p <= ' ' || *p == 0x7f) {
            separator = 1;
            continue;
        }
        if (separator) append(&title, " ", 1);
        separator = 0;
        if (*p == '&') append(&title, "&amp;", 5);
        else if (*p == '<') append(&title, "&lt;", 4);
        else if (*p == '>') append(&title, "&gt;", 4);
        else {
            if (*p == '"' || *p == '\\' || (*p == '|' && out->table_cell))
                append(&title, "\\", 1);
            append(&title, (const char *)p, 1);
        }
    }
    append(&title, "\"", 1);
    if (!title.truncated) out->used = title.used;
    xmlFree(attribute);
    return title.truncated;
}

static void render_link(projection *out, xmlNodePtr anchor, unsigned depth) {
    size_t start = out->used + (out->table_cell ? break_width(out) : 0);
    out->in_link = 1;
    render(out, anchor->children, depth);
    out->in_link = 0;
    while (start < out->used && whitespace(out->text[start])) ++start;
    if (start >= out->used || out->truncated ||
        memchr(out->text + start, '\n', out->used - start)) return;

    xmlChar *target = link_target(anchor, out->source_url);
    if (!target) return;
    size_t width = 4;
    for (const xmlChar *p = target; *p; ++p)
        width += *p == '&' ? 5 : (*p == '(' || *p == ')') ? 2 : 1;
    if (width <= out->limit - out->used) {
        insert(out, start, "[", 1);
        append(out, "](", 2);
        for (const xmlChar *p = target; *p; ++p) {
            if (*p == '&') append(out, "&amp;", 5);
            else {
                if (*p == '(' || *p == ')') append(out, "\\", 1);
                append(out, (const char *)p, 1);
            }
        }
        int title_truncated = append_link_title(out, anchor);
        append(out, ")", 1);
        out->truncated = title_truncated;
    } else out->truncated = 1;
    xmlFree(target);
}

static const char *inline_marker(const char *tag) {
    if (!strcmp(tag, "strong") || !strcmp(tag, "b")) return "**";
    if (!strcmp(tag, "em") || !strcmp(tag, "i")) return "_";
    if (!strcmp(tag, "del") || !strcmp(tag, "s") || !strcmp(tag, "strike")) return "~~";
    return NULL;
}

static void render_inline(projection *out, xmlNodePtr children, unsigned depth, const char *marker) {
    size_t start = out->used + (out->table_cell ? break_width(out) : 0);
    render(out, children, depth);
    while (start < out->used && whitespace(out->text[start])) ++start;
    if (start >= out->used || out->truncated) return;
    size_t width = strlen(marker);
    if (2 * width > out->limit - out->used) {
        out->truncated = 1;
        return;
    }
    insert(out, start, marker, width);
    append(out, marker, width);
}

static size_t code_language(xmlNodePtr node, char language[64]) {
    static const char prefix[] = "language-";
    static const char allowed[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+.-#";
    xmlChar *classes = xmlGetProp(node, BAD_CAST "class");
    size_t length = 0;
    for (const char *start = (const char *)classes; start && *start;) {
        start += strspn(start, " \t\n\r\f");
        const char *end = start + strcspn(start, " \t\n\r\f");
        if ((size_t)(end - start) > sizeof prefix - 1 &&
            !strncmp(start, prefix, sizeof prefix - 1)) {
            const char *value = start + sizeof prefix - 1;
            size_t width = (size_t)(end - value);
            if (width <= 64 && strspn(value, allowed) == width) {
                memcpy(language, value, width);
                length = width;
            }
            break;
        }
        start = end;
    }
    xmlFree(classes);
    return length;
}

static int render_code(projection *out, xmlNodePtr node, int block) {
    xmlNodePtr content = node->children;
    xmlNodePtr wrapped = NULL;
    if (block && content && !content->next && content->type == XML_ELEMENT_NODE &&
        !strcmp((const char *)content->name, "code") && !hidden(content)) {
        wrapped = content;
        content = content->children;
    }
    /* Complex children fall through to the regular hidden-aware renderer. */
    if (!content || content->next || content->type != XML_TEXT_NODE || !content->content) return 0;
    const char *start = (const char *)content->content;
    const char *end = start + strlen(start);
    if (!block)
        while (start < end && whitespace(*start)) ++start;
    while (start < end && (block ? end[-1] == '\n' : whitespace(end[-1]))) --end;
    if (start == end) return 1;

    size_t fence = block ? 3 : 1, ticks = 0, lines = 0, escaped_pipes = 0;
    int odd_backslashes = 0;
    for (const char *p = start; p < end; ++p) {
        unsigned char c = (unsigned char)*p;
        /* Preserve the normal escaping even if a later wire cap cuts a fence. */
        if (c == '<' || c == '>' || c == '&' ||
            (c < 32 && !whitespace((char)c)) || c == 127) return 0;
        if (out->table_cell && c == '|') {
            /* An odd run cannot be represented losslessly within a GFM code span. */
            if (odd_backslashes) return 0;
            ++escaped_pipes;
        }
        odd_backslashes = c == '\\' && !odd_backslashes;
        if (block && c == '\n') ++lines;
        ticks = c == '`' ? ticks + 1 : 0;
        if (ticks >= fence) fence = ticks + 1;
    }
    int pad = block || *start == '`' || end[-1] == '`';
    projection code = *out;
    if (block) line_break(&code);
    size_t separator = break_width(&code) + (size_t)code.space;
    size_t continuation = block ? (lines + 2) * code.indent : 0;
    char language[64];
    size_t language_width = wrapped ? code_language(wrapped, language) : 0;
    if (separator + continuation + (size_t)(end - start) + 2 * (fence + (size_t)pad) +
        language_width + escaped_pipes >
        out->limit - out->used)
        return -1;
    *out = code;
    flush_separator(out);
    memset(out->text + out->used, '`', fence);
    out->used += fence;
    if (language_width) append(out, language, language_width);
    if (pad) append(out, block ? "\n" : " ", 1);
    if (block) spaces(out, out->indent);
    for (const char *p = start; p < end; ++p) {
        char c = !block && whitespace(*p) ? ' ' : *p;
        if (out->table_cell && c == '|') append(out, "\\", 1);
        append(out, &c, 1);
        if (block && c == '\n') spaces(out, out->indent);
    }
    if (pad) append(out, block ? "\n" : " ", 1);
    if (block) spaces(out, out->indent);
    memset(out->text + out->used, '`', fence);
    out->used += fence;
    if (block) line_break(out);
    return 1;
}

static int visible_element(xmlNodePtr node) {
    return node->type == XML_ELEMENT_NODE && !hidden(node);
}

static int named(xmlNodePtr node, const char *tag) {
    return node->type == XML_ELEMENT_NODE && !strcmp((const char *)node->name, tag);
}

static long list_start(xmlNodePtr list) {
    xmlChar *attribute = xmlGetProp(list, BAD_CAST "start");
    if (!attribute) return 1;
    const char *value = (const char *)attribute;
    char *end;
    long start = strtol(value, &end, 10);
    int parsed = end != value;
    while (whitespace(*end)) ++end;
    int valid = parsed && !*end && start >= -999999999L && start <= 999999999L;
    xmlFree(attribute);
    return valid ? start : 1;
}

static void render_list_item(projection *out, xmlNodePtr item, unsigned depth,
                             const char *marker, size_t width) {
    projection before = *out;
    line_break(out);
    flush_break(out);
    append(out, marker, width);
    out->indent += width;
    out->item_start = out->used;
    render(out, item->children, depth);
    if (out->used == out->item_start) {
        before.truncated = out->truncated;
        *out = before;
    } else {
        out->indent = before.indent;
        out->item_start = before.item_start;
    }
}

static int render_list(projection *out, xmlNodePtr list, unsigned depth, int ordered) {
    for (xmlNodePtr child = list->children; child; child = child->next) {
        if (child->type == XML_TEXT_NODE || child->type == XML_CDATA_SECTION_NODE) {
            for (const xmlChar *p = child->content; p && *p; ++p)
                if (!whitespace((char)*p)) return 0;
        } else if (visible_element(child) && !named(child, "li")) return 0;
    }
    projection before = *out;
    if (out->indent) line_break(out);
    else paragraph_break(out);
    long ordinal = ordered ? list_start(list) : 0;
    for (xmlNodePtr item = list->children; item && !out->truncated; item = item->next) {
        if (item->type != XML_ELEMENT_NODE) continue;
        long current = ordinal++;
        if (!named(item, "li") || hidden(item)) continue;
        if (depth >= 63) {
            out->truncated = 1;
            break;
        }
        char marker[32] = "-   ";
        if (ordered) snprintf(marker, sizeof marker, "%ld.  ", current);
        render_list_item(out, item, depth + 2, marker, strlen(marker));
    }
    if (out->used == before.used) {
        before.truncated = out->truncated;
        *out = before;
    } else if (out->indent) line_break(out);
    else paragraph_break(out);
    return 1;
}

/* Render the quote's content into unused output space, then expand the
   bounded prefix backwards so nested quotes need no scratch allocation. */
static void render_quote(projection *out, xmlNodePtr node, unsigned depth) {
    projection before = *out;
    paragraph_break(out);
    size_t available = out->limit - out->used;
    size_t separator = break_width(out);
    size_t reserved = separator < available ? separator : available;
    projection content = {.text = out->text + out->used + reserved,
                          .source_url = out->source_url,
                          .limit = available - reserved,
                          .in_link = out->in_link};
    render(&content, node->children, depth);
    while (content.used && whitespace(content.text[content.used - 1])) --content.used;

    size_t retained = 0, width = 0;
    for (size_t offset = 0; offset < content.used;) {
        const char *line = content.text + offset;
        const char *end = memchr(line, '\n', content.used - offset);
        size_t length = end ? (size_t)(end - line) : content.used - offset;
        size_t prefix = width ? out->indent + 3 : 2;
        if (prefix > content.limit - width) break;
        size_t keep = content.limit - width - prefix;
        if (keep > length) keep = length;
        while (keep && keep < length && ((unsigned char)line[keep] & 0xc0) == 0x80) --keep;
        if (length && !keep) break;
        retained = offset + keep;
        width += prefix + keep;
        if (keep != length || !end) break;
        offset = retained + 1;
    }
    int truncated = content.truncated || retained < content.used;
    if (!width) {
        before.truncated = truncated;
        *out = before;
        return;
    }
    char *from = content.text + retained, *to = content.text + width;
    while (from > content.text) {
        char c = *--from;
        if (c == '\n') {
            *--to = ' ';
            *--to = '>';
            to -= out->indent;
            memset(to, ' ', out->indent);
        }
        *--to = c;
    }
    *--to = ' ';
    *--to = '>';
    flush_break(out);
    out->used += width;
    out->truncated = truncated;
    paragraph_break(out);
}

static const char *alignment(const char *start, const char *end) {
    if (equal_token(start, end, "left")) return ":---";
    if (equal_token(start, end, "right")) return "---:";
    if (equal_token(start, end, "center")) return ":---:";
    return "---";
}

static const char *table_border(xmlNodePtr cell) {
    xmlChar *attribute = xmlGetProp(cell, BAD_CAST "align");
    if (attribute) {
        const char *value = (const char *)attribute;
        const char *border = alignment(value, value + strlen(value));
        xmlFree(attribute);
        return border;
    }
    xmlChar *style = xmlGetProp(cell, BAD_CAST "style");
    const char *border = "---";
    for (const char *part = (const char *)style; part && *part;) {
        const char *end = part + strcspn(part, ";");
        const char *colon = memchr(part, ':', (size_t)(end - part));
        if (colon && equal_token(part, colon, "text-align")) border = alignment(colon + 1, end);
        part = *end ? end + 1 : end;
    }
    xmlFree(style);
    return border;
}

static void table_row(projection *out, xmlNodePtr row, unsigned depth, int border) {
    line_break(out);
    flush_break(out);
    append(out, "|", 1);
    for (xmlNodePtr cell = row->children; cell && !out->truncated; cell = cell->next) {
        if (!named(cell, "th") && !named(cell, "td")) continue;
        append(out, " ", 1);
        if (out->truncated) return;
        size_t start = out->used;
        if (border) {
            const char *marker = table_border(cell);
            append(out, marker, strlen(marker));
        } else if (!hidden(cell)) {
            projection content = {.text = out->text + start, .source_url = out->source_url,
                                  .limit = out->limit - start, .table_cell = 1, .in_link = out->in_link};
            render(&content, cell->children, depth);
            out->used += content.used;
            out->truncated = content.truncated;
        }
        size_t width = 0;
        for (size_t i = start; i < out->used && width < 3; ++i)
            if (((unsigned char)out->text[i] & 0xc0) != 0x80) ++width;
        append(out, "   ", 3 - width);
        append(out, " |", 2);
    }
}

static int render_table(projection *out, xmlNodePtr table, unsigned depth) {
    static const char *const sections[] = {"thead", "tbody", "tfoot", NULL};
    xmlNodePtr first = NULL;
    for (xmlNodePtr node = table->children; node; node = node->next) {
        if (!visible_element(node)) continue;
        if (named(node, "tr")) {
            if (!first) first = node;
        } else {
            if (!listed((const char *)node->name, sections)) return 0;
            for (xmlNodePtr row = node->children; row; row = row->next) {
                if (!visible_element(row)) continue;
                if (!named(row, "tr")) return 0;
                if (!first) first = row;
            }
        }
    }
    if (!first) return 0;
    int headings = 0;
    for (xmlNodePtr cell = first->children; cell; cell = cell->next) {
        if (cell->type != XML_ELEMENT_NODE) continue;
        if (!named(cell, "th")) return 0;
        headings = 1;
    }
    if (!headings) return 0;
    projection table_output = *out;
    for (xmlNodePtr node = table->children; node && !table_output.truncated; node = node->next) {
        if (!visible_element(node)) continue;
        int direct = named(node, "tr");
        for (xmlNodePtr row = direct ? node : node->children; row && !table_output.truncated;
             row = direct ? NULL : row->next) {
            if (!named(row, "tr") || hidden(row)) continue;
            projection complete = table_output;
            table_row(&table_output, row, depth, 0);
            if (row == first) table_row(&table_output, row, depth, 1);
            if (table_output.truncated) {
                table_output = complete;
                table_output.truncated = 1;
            }
        }
    }
    if (table_output.used == out->used && table_output.truncated) return -1;
    *out = table_output;
    line_break(out);
    return 1;
}

static void render(projection *out, xmlNodePtr node, unsigned depth) {
    static const char *const blocks[] = {
        "article", "aside", "blockquote", "dd", "div", "dl", "dt",
        "footer", "header", "hr", "main", "nav", "ol", "p", "pre", "section",
        "table", "tr", "ul", NULL
    };
    for (; node && !out->truncated; node = node->next) {
        if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) {
            literal(out, (const char *)node->content);
            continue;
        }
        if (node->type != XML_ELEMENT_NODE || hidden(node)) continue;
        if (depth == 64) {
            out->truncated = 1;
            return;
        }
        const char *tag = (const char *)node->name;
        if (!out->table_cell && !strcmp(tag, "blockquote")) {
            render_quote(out, node, depth + 1);
            continue;
        }
        if (!out->table_cell && !strcmp(tag, "hr")) {
            paragraph_break(out);
            flush_break(out);
            append(out, "* * *", 5);
            paragraph_break(out);
            continue;
        }
        if (!strcmp(tag, "br")) {
            hard_break(out);
            continue;
        }
        int ordered = !strcmp(tag, "ol");
        if (!out->table_cell && (ordered || !strcmp(tag, "ul")) &&
            render_list(out, node, depth, ordered)) continue;
        if (!out->in_link && !strcmp(tag, "a")) {
            render_link(out, node, depth + 1);
            continue;
        }
        int code_block = !strcmp(tag, "pre");
        int table_rendered = (!out->table_cell && depth < 60 && !strcmp(tag, "table"))
            ? render_table(out, node, depth + 4) : 0;
        if (table_rendered > 0) continue;
        int code_rendered = ((code_block && !out->table_cell) || !strcmp(tag, "code"))
            ? render_code(out, node, code_block) : 0;
        if (code_rendered > 0) continue;
        const char *marker = inline_marker(tag);
        if (marker) {
            render_inline(out, node->children, depth + 1, marker);
            continue;
        }
        int heading = tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6' && !tag[2];
        int item = !strcmp(tag, "li");
        int block = heading || item || listed(tag, blocks);
        int paragraph = !strcmp(tag, "p");
        if (paragraph) paragraph_break(out);
        else if (block) line_break(out);
        if (heading) {
            flush_break(out);
            append(out, "######", (size_t)(tag[1] - '0'));
            out->space = 1;
        } else if (item) {
            flush_break(out);
            append(out, "-", 1);
            out->space = 1;
        }
        render(out, node->children, depth + 1);
        if (code_rendered < 0 || table_rendered < 0) out->truncated = 1;
        if (paragraph) paragraph_break(out);
        else if (block) line_break(out);
        if (!strcmp(tag, "td") || !strcmp(tag, "th")) out->space = 1;
    }
}

char *dc_web_html_markdown(const char *html, const char *source_url, size_t limit, int *truncated) {
    *truncated = 0;
    size_t n = strlen(html);
    if (n > DC_WEB_BODY_LIMIT || limit > DC_WEB_BODY_LIMIT) return NULL;
    char *text = malloc(limit + 1);
    if (!text) return NULL;
    *text = '\0';
    if (!n) return text;
    htmlDocPtr doc = htmlReadMemory(html, (int)n, NULL, "UTF-8",
        HTML_PARSE_NONET | HTML_PARSE_NODEFDTD | HTML_PARSE_NOERROR |
        HTML_PARSE_NOWARNING | HTML_PARSE_COMPACT);
    if (!doc) {
        free(text);
        return NULL;
    }
    projection out = {.text = text, .source_url = source_url, .limit = limit};
    render(&out, xmlDocGetRootElement(doc), 0);
    xmlFreeDoc(doc);
    while (out.used && whitespace(text[out.used - 1])) --out.used;
    text[out.used] = '\0';
    *truncated = out.truncated;
    return text;
}
