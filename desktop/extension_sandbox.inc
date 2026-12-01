#define SANDBOX_HOST "python-sandboxed"

static int sandbox_requested(J *manifest)
{
    return eq(str(manifest, "permissionModel"), "sandboxed");
}

static int sandbox_manifest_valid(J *manifest)
{
    if (!get(manifest, "permissionModel")) return 1;
    const char *model = str(manifest, "permissionModel");
    if (eq(model, "trusted-full-host")) return 1;
    return eq(model, "sandboxed") && eq(str(manifest, "kind"), "plugin") &&
        eq(str(get(manifest, "engines"), "host"), "python") && !get(manifest, "client");
}

static sandbox_slot *sandbox_lookup(extension_state *e, const char *identity)
{
    for (size_t i = 0; i < EXTENSION_SANDBOX_LIMIT; i++)
        if (e->isolated[i].worker && eq(e->isolated[i].identity, identity)) return &e->isolated[i];
    return NULL;
}

static sandbox_slot *sandbox_available(extension_state *e, const char *identity)
{
    sandbox_slot *current = sandbox_lookup(e, identity);
    if (current) return current;
    for (size_t i = 0; i < EXTENSION_SANDBOX_LIMIT; i++)
        if (!e->isolated[i].worker) return &e->isolated[i];
    return NULL;
}

static void sandbox_slot_close(sandbox_slot *slot)
{
    if (!slot) return;
#if defined(__APPLE__)
    dc_worker_guest_close_macos(slot->worker, slot->guest_task);
#else
    dc_worker_close(slot->worker);
#endif
    *slot = (sandbox_slot){0};
}

static void sandbox_close_all(extension_state *e)
{
    for (size_t i = 0; i < EXTENSION_SANDBOX_LIMIT; i++) sandbox_slot_close(&e->isolated[i]);
}

static dc_worker *extension_worker(extension_state *e, const char *host, const char *identity)
{
    if (eq(host, "node-dsh")) return e->dsh;
    if (eq(host, "python")) return e->python_worker;
    if (!eq(host, SANDBOX_HOST)) return NULL;
    sandbox_slot *slot = sandbox_lookup(e, identity);
    return slot ? slot->worker : NULL;
}

static size_t extension_workers(extension_state *e,dc_worker *workers[2+EXTENSION_SANDBOX_LIMIT])
{
    size_t count=0;
    if(e->dsh)workers[count++]=e->dsh;
    if(e->python_worker)workers[count++]=e->python_worker;
    for(size_t i=0;i<EXTENSION_SANDBOX_LIMIT;i++)
        if(e->isolated[i].worker)workers[count++]=e->isolated[i].worker;
    return count;
}

#if defined(__APPLE__) || defined(__linux__)
static int private_directory(const char *path)
{
    struct stat status;
    if (!mkdir(path, 0700)) return 1;
    return !lstat(path, &status) && S_ISDIR(status.st_mode) &&
        status.st_uid == geteuid() && !(status.st_mode & 077);
}
#endif

static const char *sandbox_platform_reason(void)
{
#if defined(__APPLE__) || defined(__linux__)
    return NULL;
#else
    return "worker_os_sandbox_unavailable";
#endif
}

#if defined(__APPLE__)
static void sandbox_reclaim_inactive(dc_store *s)
{
    char root[PATH_MAX];
    int length = snprintf(root, sizeof root, "%s/PythonSandbox", s->directory);
    if (length >= 0 && length < (int)sizeof root) dc_worker_guest_reclaim_macos(root);
}

static int sandbox_macos_root(dc_store *s, char root[PATH_MAX])
{
    int length = snprintf(root, PATH_MAX, "%s/PythonSandbox", s->directory);
    return length >= 0 && length < PATH_MAX && private_directory(root);
}

#endif

static const char *extension_manifest_gate(dc_store *s,J *manifest)
{
    if(!sandbox_requested(manifest))
        return dc_extension_gate(s,get(manifest,"engines"),str(manifest,"kind"));
    if(!sandbox_manifest_valid(manifest)||!eq(str(get(manifest,"engines"),"dunlin"),"desktop@1"))
        return "invalid_extension_permission_model";
    const char *reason=sandbox_platform_reason();
    if(reason)return reason;
#if defined(__APPLE__)
    /* Activation verifies the sealed guest, which supplies its own Python. */
    (void)s;
    return NULL;
#else
    extension_state *e=s->extensions;
    return e&&e->python&&e->assets?NULL:"python_environment_not_ready";
#endif
}

static const char *sandbox_start(dc_store *s, extension_state *e, const char *identity,
    const char *package_path, J *files, char canonical_path[PATH_MAX], const dc_hooks *hooks,
    sandbox_slot *slot)
{
#if defined(__APPLE__)
    (void)e;
    (void)identity;
    char root[PATH_MAX];
    if (!sandbox_macos_root(s, root))
        return "invalid_worker_sandbox_roots";
    slot->worker = dc_worker_guest_open_macos(root, package_path, files, slot->guest_task,
        slot->guest_assets_sha256, hooks);
    if (!slot->worker) return "worker_os_sandbox_unavailable";
    memcpy(canonical_path, DC_WORKER_GUEST_ROOT, sizeof DC_WORKER_GUEST_ROOT);
    return NULL;
#elif defined(__linux__)
    (void)files;
    if (!e->python || !e->assets) return "python_environment_not_ready";
    char root[PATH_MAX], home[PATH_MAX], bootstrap[PATH_MAX];
    if (!realpath(package_path, canonical_path) ||
        snprintf(root, sizeof root, "%s/PythonSandbox", s->directory) >= (int)sizeof root ||
        snprintf(home, sizeof home, "%s/%s", root, identity) >= (int)sizeof home ||
        snprintf(bootstrap, sizeof bootstrap, "%s/hosts/python/worker.py", e->assets) >= (int)sizeof bootstrap ||
        !private_directory(root) || !private_directory(home)) return "invalid_worker_sandbox_roots";
    char *diagnostic = NULL;
    slot->worker = dc_worker_open_sandboxed_python(e->python, bootstrap, canonical_path, home,
        hooks, &diagnostic);
    free(diagnostic);
    return slot->worker ? NULL : "worker_os_sandbox_unavailable";
#else
    (void)s; (void)e; (void)identity; (void)package_path; (void)canonical_path;
    (void)files; (void)hooks; (void)slot;
    return sandbox_platform_reason();
#endif
}
