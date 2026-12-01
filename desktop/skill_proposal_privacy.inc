/* Private literals are collected only from the selected, bounded UTF-8 pair.
 * They never leave this request and are checked against decoded editor fields. */
static int proposal_identifier_byte(unsigned char byte)
{
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
        (byte >= '0' && byte <= '9') || byte == '_';
}

static int proposal_private_identifier(const unsigned char *start, const unsigned char *end)
{
    if (end - start < 6 || *start == '_' || end[-1] == '_') return 0;
    unsigned separators = 0, kinds = 0, segment = 0;
    int mixed_segment = 0;
    /* Require a segmented identifier with letters and digits. An ordinary
     * word, algorithm name or technical constant such as UTF_8 is unchanged. */
    for (const unsigned char *p = start; p < end; p++) {
        if (*p == '_') {
            if (!segment) return 0;
            separators++;
            segment = 0;
            continue;
        }
        unsigned kind = *p >= '0' && *p <= '9' ? 1u : 2u;
        kinds |= kind;
        segment |= kind;
        if (segment == 3) mixed_segment = 1;
    }
    return kinds == 3 && separators && (separators > 1 || mixed_segment);
}

static unsigned proposal_closing_quote(unsigned character)
{
    switch (character) {
    case '"': case '\'': case '`': return character;
    case 0x2018: return 0x2019;
    case 0x201c: return 0x201d;
    default: return 0;
    }
}

static int proposal_path_boundary(unsigned character)
{
    if (!character || whitespace(character)) return 1;
    if (character < 128) return strchr("\"'`<>(){}[],;:!?=|", (int)character) != NULL;
    switch (character) {
    case 0x2018: case 0x2019: case 0x201c: case 0x201d:
    case 0x3001: case 0x3002: case 0xff01: case 0xff0c:
    case 0xff08: case 0xff09: case 0xff1a: case 0xff1b: case 0xff1f:
        return 1;
    default:
        return 0;
    }
}

static const unsigned char *proposal_path_end(const unsigned char *start, unsigned previous)
{
    /* A slash in a URL, a word or a relative path is not a local root. */
    if (*start != '/' || start[1] == '/' || !proposal_path_boundary(previous)) return start;
    unsigned quote = proposal_closing_quote(previous);
    if (quote) {
        for (const unsigned char *p = start + 1; *p;) {
            size_t width;
            unsigned character = codepoint(p, &width);
            if (character == quote) return p;
            if (character == '\n' || character == '\r' || character == previous) break;
            p += width;
        }
    }
    const unsigned char *p = start + 1;
    while (*p) {
        size_t width;
        unsigned character = codepoint(p, &width);
        if (proposal_path_boundary(character)) break;
        p += width;
    }
    while (p > start + 1 && p[-1] == '.') p--;
    return p;
}

static int proposal_remember_literal(J *values, const unsigned char *start, const unsigned char *end)
{
    char *key = strndup((const char *)start, (size_t)(end - start));
    if (!key) return 0;
    int stored = json_object_object_add(values, key, NULL) == 0;
    free(key);
    return stored;
}

static int proposal_remember_path_identifiers(J *values,
    const unsigned char *start, const unsigned char *end)
{
    for (const unsigned char *p = start; p < end;) {
        if (!proposal_identifier_byte(*p)) {
            p++;
            continue;
        }
        const unsigned char *next = p + 1;
        while (next < end && proposal_identifier_byte(*next)) next++;
        if (proposal_private_identifier(p, next) && !proposal_remember_literal(values, p, next))
            return 0;
        p = next;
    }
    return 1;
}

static J *proposal_mask_text(const char *source, J *values)
{
    static const char local_path[] = "[path]";
    static const char private_identifier[] = "[id]";
    /* The source is already bounded by the verified draft snapshot. Every
     * iteration consumes at least one source byte. */
    char *masked = malloc(strlen(source) * sizeof local_path + 1);
    if (!masked) return NULL;
    size_t used = 0;
    unsigned previous = 0;
    const unsigned char *p = (const unsigned char *)source;
    while (*p) {
        const unsigned char *end = proposal_path_end(p, previous);
        const char *replacement = NULL;
        size_t replacement_size = 0;
        if (end > p + 1) {
            if (!proposal_remember_path_identifiers(values, p, end)) goto failed;
            replacement = local_path;
            replacement_size = sizeof local_path - 1;
            /* The masked span ends before a delimiter. */
            previous = '/';
        } else if (proposal_identifier_byte(*p)) {
            end = p + 1;
            while (proposal_identifier_byte(*end)) end++;
            if (proposal_private_identifier(p, end)) {
                replacement = private_identifier;
                replacement_size = sizeof private_identifier - 1;
            }
            previous = end[-1];
        } else {
            size_t width;
            previous = codepoint(p, &width);
            end = p + width;
        }
        if (replacement && !proposal_remember_literal(values, p, end)) goto failed;
        size_t length = replacement ? replacement_size : (size_t)(end - p);
        memcpy(masked + used, replacement ? replacement : (const char *)p, length);
        used += length;
        p = end;
    }
    J *result = json_object_new_string_len(masked, (int)used);
    free(masked);
    return result;
failed:
    free(masked);
    return NULL;
}

static J *proposal_mask_pair(J *input, J *values)
{
    J *pair = json_object_new_object();
    const char *const roles[] = {"user", "assistant"};
    if (!pair) return NULL;
    for (size_t i = 0; i < sizeof roles / sizeof *roles; i++) {
        const char *original = str(input, roles[i]);
        J *safe = original ? proposal_mask_text(original, values) : NULL;
        if (!safe || json_object_object_add(pair, roles[i], safe)) {
            json_object_put(safe);
            json_object_put(pair);
            return NULL;
        }
    }
    return pair;
}

static int proposal_text_echoes_literal(J *field, J *values)
{
    const char *candidate = json_object_get_string(field);
    if (!candidate) return 0;
    json_object_object_foreach(values, literal, unused) {
        (void)unused;
        if (strstr(candidate, literal)) return 1;
    }
    return 0;
}

static int proposal_echoes_literal(J *fields, J *values)
{
    if (!json_object_object_length(values)) return 0;
    json_object_object_foreach(fields, name, field) {
        (void)name;
        if (json_object_is_type(field, json_type_string)) {
            if (proposal_text_echoes_literal(field, values)) return 1;
        } else {
            for (size_t i = 0; i < json_object_array_length(field); i++)
                if (proposal_text_echoes_literal(json_object_array_get_idx(field, i), values))
                    return 1;
        }
    }
    return 0;
}
