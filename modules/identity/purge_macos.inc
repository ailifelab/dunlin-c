/* Included by identity.c on macOS. Only descend through held directory
 * descriptors. Links are unlinked as leaves, never used as directories. */
#include <dirent.h>

static int purge_children(int fd, dev_t device, int top)
{
    int scan = dup(fd);
    if (scan < 0) return 0;
    DIR *dir = fdopendir(scan);
    if (!dir) { close(scan); return 0; }
    int ok = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { ok = !errno; break; }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") ||
            (top && !strcmp(name, "desktop.lock"))) continue;
        struct stat st;
        if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) || st.st_dev != device) break;
        if (S_ISDIR(st.st_mode)) {
            int child = openat(fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child < 0) break;
            struct stat actual;
            int done = !fstat(child, &actual) && actual.st_dev == device &&
                actual.st_ino == st.st_ino && purge_children(child, device, 0);
            close(child);
            if (!done || unlinkat(fd, name, AT_REMOVEDIR)) break;
        } else if (unlinkat(fd, name, 0)) break;
    }
    closedir(dir);
    return ok;
}

static int purge_statement(dc_identity_catalog *c, const char *sql, const char *id)
{
    sqlite3_stmt *q = prep(c, sql);
    if (q) bind(q, 1, id);
    return step(q);
}

/* hidden=2 is a durable, non-restorable tombstone. Keep the original inode
 * across retries so a replacement directory cannot be erased by a retry. */
static J *purge_identity(dc_identity_catalog *c, const char *id, const char *name)
{
    if (!name || !*name || !strcmp(id, "local")) return reply(0, "identity_protected", NULL);
    sqlite3_stmt *q = prep(c,
        "SELECT hidden FROM identities WHERE id=? AND name=? AND hidden IN (1,2) "
        "AND id<>(SELECT selected FROM identity_state) AND NOT EXISTS "
        "(SELECT 1 FROM identities g,json_each(g.members) m WHERE g.hidden=0 AND m.value=identities.id)");
    if (!q) return reply(0, "storage_error", NULL);
    bind(q, 1, id); bind(q, 2, name);
    int state = sqlite3_step(q)==SQLITE_ROW ? sqlite3_column_int(q, 0) : 0;
    sqlite3_finalize(q);
    if (!state) return reply(0, "identity_protected", NULL);

    const char *error = "identity_unsafe_directory";
    int flags = O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC;
    int root = open(c->root, flags), parent = -1, home = -1, lock = -1;
    struct stat base, st, file;
    if (root < 0 || fstat(root, &base)) goto out;
    parent = openat(root, "Identities", flags);
    if (parent < 0 || fstat(parent, &st) || st.st_dev != base.st_dev ||
        st.st_uid != geteuid() || (st.st_mode & 077)) goto out;
    home = openat(parent, id, flags);
    if (home < 0 && !(state == 2 && errno == ENOENT)) goto out;
    if (home >= 0) {
        if (fstat(home, &st) || st.st_dev != base.st_dev || st.st_uid != geteuid() ||
            (st.st_mode & 077)) goto out;
        if (state == 2) {
            q = prep(c, "SELECT 1 FROM identity_purges WHERE id=? AND device=? AND inode=?");
            if (!q) goto out;
            bind(q, 1, id);
            sqlite3_bind_int64(q, 2, st.st_dev);
            sqlite3_bind_int64(q, 3, st.st_ino);
            int same = sqlite3_step(q) == SQLITE_ROW;
            sqlite3_finalize(q);
            if (!same) goto out;
        }
        lock = openat(home, "desktop.lock", O_CREAT|O_RDWR|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC, 0600);
        if (lock < 0 || fstat(lock, &file) || !S_ISREG(file.st_mode) || file.st_nlink != 1) goto out;
        if (flock(lock, LOCK_EX|LOCK_NB)) { error = "identity_in_use"; goto out; }
    }
    error = "storage_error";
    if (state == 1) {
        if (sqlite3_exec(c->db, "BEGIN IMMEDIATE", NULL, NULL, NULL)) goto out;
        if (sqlite3_exec(c->db, "CREATE TABLE IF NOT EXISTS identity_purges("
            "id TEXT PRIMARY KEY,device INTEGER,inode INTEGER)", NULL, NULL, NULL)) goto rollback;
        q = prep(c, "INSERT INTO identity_purges VALUES(?,?,?)");
        if (!q) goto rollback;
        bind(q, 1, id);
        sqlite3_bind_int64(q, 2, st.st_dev);
        sqlite3_bind_int64(q, 3, st.st_ino);
        if (!step(q) || !purge_statement(c,
            "UPDATE identities SET hidden=2 WHERE id=? AND hidden=1", id) ||
            sqlite3_changes(c->db)!=1 || sqlite3_exec(c->db,"COMMIT",NULL,NULL,NULL)) goto rollback;
    }
    error = "identity_purge_pending";
    if (home >= 0 && (!purge_children(home, st.st_dev, 1) ||
        fstatat(parent, id, &file, AT_SYMLINK_NOFOLLOW) || file.st_ino != st.st_ino ||
        file.st_dev != st.st_dev || unlinkat(home, "desktop.lock", 0) ||
        unlinkat(parent, id, AT_REMOVEDIR))) goto out;
    if (sqlite3_exec(c->db, "BEGIN IMMEDIATE", NULL, NULL, NULL)) goto out;
    if (!purge_statement(c, "UPDATE identities SET members=(SELECT json_group_array(value) "
        "FROM json_each(identities.members) WHERE value<>?1) WHERE hidden<>0 AND kind='shared' "
        "AND EXISTS(SELECT 1 FROM json_each(identities.members) WHERE value=?1)", id) ||
        !purge_statement(c, "DELETE FROM identity_purges WHERE id=?", id) ||
        !purge_statement(c, "DELETE FROM identities WHERE id=? AND hidden=2", id) ||
        sqlite3_changes(c->db)!=1 || sqlite3_exec(c->db,"COMMIT",NULL,NULL,NULL)) goto rollback;
    error = NULL;
    goto out;
rollback:
    sqlite3_exec(c->db,"ROLLBACK",NULL,NULL,NULL);
out:
    if (lock >= 0) close(lock);
    if (home >= 0) close(home);
    if (parent >= 0) close(parent);
    if (root >= 0) close(root);
    J *rows = list(c);
    return reply(!error && rows, error ? error : rows ? NULL : "storage_error", rows);
}
