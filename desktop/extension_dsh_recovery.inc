/* A successful isolated rehearsal leaves a disabled binding and a review
 * pinned to the exact inputs of the later, separately approved activation. */
#if defined(__APPLE__)
typedef struct {
    char package_digest[65];
    char configuration_digest[65];
    char engine_digest[65];
} recovery_review;

static int trusted_python_registered(dc_store *,extension_state *);
static const char *probe_trusted_python(dc_store *,extension_state *,char version[33],const dc_hooks *);

static int recovery_review_exists(dc_store *s, const char *source,
    const char *package, const char *version)
{
    sqlite3_stmt *q = prep(s, "SELECT 1 FROM extension_dsh_recovery_reviews"
        " WHERE source=? AND package=? AND version=?");
    if (q) {bind(q, 1, source); bind(q, 2, package); bind(q, 3, version);}
    int row = q ? sqlite3_step(q) : SQLITE_ERROR;
    sqlite3_finalize(q);
    return row == SQLITE_ROW ? 1 : row == SQLITE_DONE ? 0 : -1;
}

static int recovery_review_inputs(dc_store *s, extension_state *e,
    const char *digest, J *config, const char *guest_assets, recovery_review *review)
{
    if (!client_data_digest(digest)) return 0;
    memcpy(review->package_digest, digest, sizeof review->package_digest);
    dl_switch_config_hash(json_object_to_json_string_ext(config, JSON_C_TO_STRING_PLAIN),
        review->configuration_digest);
    if (guest_assets) {
        if (!client_data_digest(guest_assets)) return 0;
        memcpy(review->engine_digest, guest_assets, sizeof review->engine_digest);
    } else {
        if (!dc_worker_alive(e->dsh)) return 0;
        J *identity = compat_live_identity(s, e);
        if (!identity) return 0;
        dl_switch_config_hash(json_object_to_json_string_ext(identity, JSON_C_TO_STRING_PLAIN),
            review->engine_digest);
        json_object_put(identity);
    }
    return 1;
}

static int recovery_review_save(dc_store *s, const char *source, const char *package,
    const char *version, const recovery_review *review)
{
    sqlite3_stmt *q = prep(s, "INSERT INTO extension_dsh_recovery_reviews"
        "(source,package,version,digest,configuration,engine) VALUES(?,?,?,?,?,?)"
        " ON CONFLICT(source,package,version) DO UPDATE SET digest=excluded.digest,"
        " configuration=excluded.configuration,engine=excluded.engine");
    if (q) {
        bind(q, 1, source); bind(q, 2, package); bind(q, 3, version);
        bind(q, 4, review->package_digest); bind(q, 5, review->configuration_digest);
        bind(q, 6, review->engine_digest);
    }
    return step(q) && sqlite3_changes(s->db) == 1;
}

static const char *recovery_review_gate(dc_store *s, extension_state *e,
    const char *source, const char *package, const char *version, const char *digest, J *config,
    const char *guest_assets)
{
    sqlite3_stmt *q = prep(s, "SELECT digest,configuration,engine FROM extension_dsh_recovery_reviews"
        " WHERE source=? AND package=? AND version=?");
    if (q) {bind(q, 1, source); bind(q, 2, package); bind(q, 3, version);}
    int row = q ? sqlite3_step(q) : SQLITE_ERROR;
    const char *error = NULL;
    if (row == SQLITE_ROW) {
        recovery_review review;
        if (!recovery_review_inputs(s, e, digest, config, guest_assets, &review) ||
            !eq(review.package_digest, (const char *)sqlite3_column_text(q, 0)) ||
            !eq(review.configuration_digest, (const char *)sqlite3_column_text(q, 1)) ||
            !eq(review.engine_digest, (const char *)sqlite3_column_text(q, 2)))
            error = "extension_recovery_review_changed";
    } else if (row != SQLITE_DONE) error = "storage_error";
    sqlite3_finalize(q);
    return error;
}

static int recovery_review_clear(dc_store *s, const char *source,
    const char *package, const char *version)
{
    sqlite3_stmt *q = prep(s, "DELETE FROM extension_dsh_recovery_reviews"
        " WHERE source=? AND package=? AND version=?");
    if (q) {bind(q, 1, source); bind(q, 2, package); bind(q, 3, version);}
    return step(q) && recovery_review_exists(s, source, package, version) == 0;
}

static const char *isolated_recovery_trial(dc_store *s, extension_state *e, const char *source,
    const char *package, const char *digest, const char *path, J *files, J *manifest,
    J *config, int python, recovery_review *review, const dc_hooks *hooks)
{
    char root[PATH_MAX], identity[65];
    /* Share the existing private, lease-marked disposable guest root. */
    if (!sandbox_macos_root(s, root)) return "extension_recovery_trial_unavailable";
    package_identity(source, package, identity);
    const char *entry = str(manifest, "entry");
    if (python) {
        char assets[65];
        const char *error = dc_worker_guest_trial_macos(root, path, files, identity,
            entry ? entry : "index.ts", config, assets, hooks);
        if (error) return error;
        return recovery_review_inputs(s, e, digest, config, assets, review) ?
            NULL : "extension_recovery_trial_unavailable";
    }
    if (!recovery_review_inputs(s, e, digest, config, NULL, review))
        return "extension_recovery_trial_unavailable";
    return dc_worker_guest_trial_dsh_macos(root, path, files, identity,
        entry ? entry : "index.ts", config, e->dsh, hooks);
}
#else
typedef void recovery_review;
#endif
