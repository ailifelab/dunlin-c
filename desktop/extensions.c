#if defined(__linux__) && defined(__x86_64__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#define _XOPEN_SOURCE 700
#include "store_sql.h"
#include "extensions.h"
#include "plan_review.h"
#include "extension_mutex.h"
#include "chat_workspace.h"
#include "catalog.h"
#include "config_registry.h"
#include "model_helpers.h"
#include "package_store.h"
#include "dunlin/extension_services.h"
#include "dunlin/extension_resources.h"
#include "dunlin/plugin_port.h"
#include "dunlin/worker_sandbox.h"
#if defined(__APPLE__)
#include "worker_guest_macos.h"
#include "workspace_commands.h"
#elif defined(__linux__) && defined(DUNLIN_WITH_DSH)
#include "../compat/dsh/linux_runtime.h"
#include "../modules/extensions/script_worker.h"
#if defined(__x86_64__)
#define DUNLIN_SEALED_SCRIPT_IMAGE
#include "../dunlin-compact/platform/script_image.h"
#include <linux/memfd.h>
#include <sys/syscall.h>
#endif
#endif
#include "dunlin/workflow_worker.h"
#include "dunlin/ptc_worker.h"
#include "dunlin/content_hash.h"
#include "dunlin/extension_switch.h"
#include "dunlin/terminal.h"
#include "agent_limits.h"
#include "dunlin/compact/json.h"
#include <sys/stat.h>
#include <fcntl.h>
#include <dirent.h>
#include <ftw.h>
#include <errno.h>
#include <openssl/evp.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
#if defined(__APPLE__)
#include <Security/Security.h>
#endif
typedef struct json_object J;
enum { EXTENSION_SANDBOX_LIMIT = 16 };
typedef struct {
    char identity[65];
    dc_worker *worker;
#if defined(__APPLE__)
    char guest_task[PATH_MAX];
    char guest_assets_sha256[65];
#endif
} sandbox_slot;
typedef struct {
#ifdef DUNLIN_SEALED_SCRIPT_IMAGE
    int script_image;
    struct stat script_source;
    char script_digest[65];
#endif
    extension_mutex mutex;unsigned users;dc_worker *dsh,*python_worker;sandbox_slot isolated[EXTENSION_SANDBOX_LIMIT];char *assets,*managed_assets;char *node;char *python;int python_resources;J *active;const dc_environment_provider_v1 *provider;dc_environment_detector detect;dc_environment_profile_preparer prepare_profile;dc_environment_release_resolver resolve_release;dc_environment_release_supported supports_release;dl_terminal_pool *terminals;
    char python_runtime_digest[65];
    sqlite3_int64 unpersisted_fault_captures;
    int fault_isolation_unconfirmed;
    J *observed_bundled_identity;
} extension_state;
#include "../modules/json_fields.h"
static int id(const char *s){return s&&*s&&strlen(s)<=256&&strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_:./@+")==strlen(s);}
static J *reply(int ok,const char *error,J *data){J *o=json_object_new_object();json_object_object_add(o,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(o,"error",json_object_new_string(error));if(data)json_object_object_add(o,"data",data);return o;}
static J *fail(const char *code){return reply(0,code,NULL);}
static extension_state *state(dc_store *s){if(!s->extensions){extension_state *e=calloc(1,sizeof *e);if(e){if(!extension_mutex_init(&e->mutex)){free(e);e=NULL;}else{e->users=1;e->active=json_object_new_object();if(!e->active){extension_mutex_destroy(&e->mutex);free(e);e=NULL;}}}s->extensions=e;}return s->extensions;}
static int register_environment_unlocked(dc_store *s,const dc_environment_provider_v1 *provider){if(!s||!provider||provider->abi_version!=1||!eq(provider->engine,"node-dsh")||!provider->version||!provider->baseline||!provider->prepare)return 0;extension_state *e=state(s);if(!e||e->dsh)return 0;if(e->provider!=provider){e->resolve_release=NULL;e->supports_release=NULL;}e->provider=provider;return 1;}
static void package_identity(const char *source,const char *package,char out[65]){char joined[1024];snprintf(joined,sizeof joined,"%s:%s",source,package);dc_sha256(joined,strlen(joined),out);}
#include "extension_sandbox.inc"
static void clear_host(extension_state *e,const char *host){J *next=json_object_new_object();json_object_object_foreach(e->active,key,value){if(!eq(str(value,"host"),host))json_object_object_add(next,key,json_object_get(value));else dl_terminal_close_owner(e->terminals,key);}json_object_put(e->active);e->active=next;}
#include "extension_client_data.inc"
#include "extension_switches.inc"
static J *environment(dc_store *);
static int stop_dsh_environment(dc_store *,extension_state *);
static int pending_harvest(dc_store *,dc_worker *,J *,const char *);
#include "compatibility_engine.inc"
#include "extension_dsh_recovery.inc"
#include "workflow_host.inc"

enum { FAULT_LOG_LIMIT=200, FAULT_DIAGNOSTIC_BYTES=8192 };
#define FAULT_UNRESOLVED "isolation_result='unconfirmed' AND isolation_resolved=0"
#define FAULT_PINNED_IDS "SELECT id FROM extension_faults WHERE " FAULT_UNRESOLVED
#define FAULT_MATCH_VERSION(alias) "source=" alias ".source AND package=" alias ".package AND version=" alias ".version"
#define FAULT_VERSION_BLOCKED(alias) "(EXISTS(SELECT 1 FROM extension_fault_holds WHERE " FAULT_MATCH_VERSION(alias) ") OR " \
 "EXISTS(SELECT 1 FROM extension_faults WHERE " FAULT_MATCH_VERSION(alias) " AND " FAULT_UNRESOLVED "))"

static void fault_capture_failed(dc_store *s, sqlite3_int64 fault_id, const char *status){
 if(fault_id>0){
  sqlite3_stmt *q=prep(s,"INSERT INTO extension_fault_capture_status(fault,status) VALUES(?1,?2)");
  if(q){sqlite3_bind_int64(q,1,fault_id);bind(q,2,status);}
  step(q);
 }
 if(!sql(s,"UPDATE extension_fault_policy SET capture_failures=min(capture_failures+1,9223372036854775807) WHERE singleton=1")){
  extension_state *e=state(s);
  if(e&&e->unpersisted_fault_captures<INT64_MAX)e->unpersisted_fault_captures++;
 }
}

/* An old reader may add rows while this runtime is absent. Opening the store
 * and recording ordinary faults both catch up from the same frozen boundary. */
static void fault_rotate(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT f.id,p.legacy_through FROM extension_fault_policy p, extension_faults f "
                        "WHERE p.singleton=1 AND f.id>p.legacy_through AND f.id NOT IN (" FAULT_PINNED_IDS ") "
                        "ORDER BY f.id DESC LIMIT 1 OFFSET ?1");
 if(q)sqlite3_bind_int(q,1,FAULT_LOG_LIMIT);
 int rc=q?sqlite3_step(q):SQLITE_ERROR;
 sqlite3_int64 cutoff=rc==SQLITE_ROW?sqlite3_column_int64(q,0):0;
 sqlite3_int64 legacy=rc==SQLITE_ROW?sqlite3_column_int64(q,1):0;
 sqlite3_finalize(q);
 if(rc!=SQLITE_ROW||!sql(s,"SAVEPOINT dunlin_fault_rotation"))return;
 /* The desktop store also runs with foreign keys disabled. */
 static const char *const deletes[]={
  "DELETE FROM extension_fault_details WHERE fault>?1 AND fault<=?2 AND fault NOT IN (" FAULT_PINNED_IDS ")",
  "DELETE FROM extension_fault_package_digests WHERE fault>?1 AND fault<=?2 AND fault NOT IN (" FAULT_PINNED_IDS ")",
  "DELETE FROM extension_fault_capture_status WHERE fault>?1 AND fault<=?2 AND fault NOT IN (" FAULT_PINNED_IDS ")",
  "DELETE FROM extension_faults WHERE id>?1 AND id<=?2 AND id NOT IN (" FAULT_PINNED_IDS ")"
 };
 int ok=1;
 for(size_t i=0;ok&&i<sizeof deletes/sizeof *deletes;i++){
  q=prep(s,deletes[i]);
  if(q){sqlite3_bind_int64(q,1,legacy);sqlite3_bind_int64(q,2,cutoff);}
  ok=step(q);
 }
 if(ok){
  int removed=sqlite3_changes(s->db);
  q=prep(s,"UPDATE extension_fault_policy SET rotated_count=min(rotated_count+?1,9223372036854775807) WHERE singleton=1");
  if(q)sqlite3_bind_int(q,1,removed);
  ok=step(q);
 }
 if(ok&&sql(s,"RELEASE dunlin_fault_rotation"))return;
 sql(s,"ROLLBACK TO dunlin_fault_rotation; RELEASE dunlin_fault_rotation;");
}

int dc_extensions_schema(dc_store *s){
 int ready=sql(s,
 "CREATE TABLE IF NOT EXISTS compatibility_environment(singleton INTEGER PRIMARY KEY CHECK(singleton=1),desired INTEGER NOT NULL DEFAULT 0,state TEXT NOT NULL DEFAULT 'off',node TEXT NOT NULL DEFAULT '',generation INTEGER NOT NULL DEFAULT 0,error TEXT NOT NULL DEFAULT '');INSERT OR IGNORE INTO compatibility_environment(singleton) VALUES(1);UPDATE compatibility_environment SET state='stopped' WHERE state='ready';"
 "CREATE TABLE IF NOT EXISTS compatibility_candidate(singleton INTEGER PRIMARY KEY CHECK(singleton=1),path TEXT NOT NULL);"
 "CREATE TABLE IF NOT EXISTS extension_versions(source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,digest TEXT NOT NULL,manifest TEXT NOT NULL,path TEXT NOT NULL,files TEXT NOT NULL,quarantined INTEGER NOT NULL DEFAULT 0,error TEXT NOT NULL DEFAULT '',PRIMARY KEY(source,package,version));"
 "CREATE TABLE IF NOT EXISTS extension_bindings(source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,enabled INTEGER NOT NULL DEFAULT 0,runtime_instance TEXT NOT NULL DEFAULT '',PRIMARY KEY(source,package));"
 "CREATE TABLE IF NOT EXISTS extension_configuration(source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,config TEXT NOT NULL,PRIMARY KEY(source,package,version));"
 "CREATE TABLE IF NOT EXISTS extension_client_sessions(chat TEXT PRIMARY KEY,source TEXT NOT NULL,package TEXT NOT NULL,root TEXT NOT NULL);"
 "CREATE TABLE IF NOT EXISTS extension_agent_scopes(scope TEXT NOT NULL,chat TEXT NOT NULL,parent TEXT NOT NULL,PRIMARY KEY(scope,chat));"
 "CREATE TABLE IF NOT EXISTS extension_agent_jobs(job TEXT PRIMARY KEY,chat TEXT NOT NULL,message TEXT NOT NULL,call TEXT NOT NULL,source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,instance TEXT NOT NULL,config_hash TEXT NOT NULL,registry_revision INTEGER NOT NULL,request_hash TEXT NOT NULL,state TEXT NOT NULL,effect_sequence INTEGER NOT NULL);"
 "CREATE TABLE IF NOT EXISTS extension_agent_inputs(chat TEXT NOT NULL,id TEXT NOT NULL,kind TEXT NOT NULL,body TEXT NOT NULL,call TEXT NOT NULL,status TEXT NOT NULL DEFAULT 'queued',job TEXT NOT NULL DEFAULT '',PRIMARY KEY(chat,id));"
 "CREATE TABLE IF NOT EXISTS extension_agent_sessions(chat TEXT PRIMARY KEY,source TEXT NOT NULL,package TEXT NOT NULL,parent TEXT NOT NULL,metadata TEXT NOT NULL,created_call TEXT NOT NULL);"
 "CREATE TABLE IF NOT EXISTS extension_native_effects(call TEXT NOT NULL,sequence INTEGER NOT NULL,method TEXT NOT NULL,args_hash TEXT NOT NULL,status TEXT NOT NULL,PRIMARY KEY(call,sequence));"
 "CREATE TABLE IF NOT EXISTS extension_native_settings(call TEXT PRIMARY KEY,sequence INTEGER NOT NULL,config_hash TEXT NOT NULL,status TEXT NOT NULL);UPDATE extension_native_settings SET status='unknown' WHERE status='pending';"
 "CREATE TABLE IF NOT EXISTS extension_native_scopes(call TEXT PRIMARY KEY,instance TEXT NOT NULL,chat TEXT NOT NULL,surface TEXT NOT NULL,operation TEXT NOT NULL);");
 if(ready)ready=sql(s,
 "CREATE TABLE IF NOT EXISTS extension_forks(chat TEXT PRIMARY KEY,parent TEXT NOT NULL,through INTEGER NOT NULL,source_hash TEXT NOT NULL);"
 "CREATE TABLE IF NOT EXISTS extension_presentations(source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,digest TEXT NOT NULL,value TEXT NOT NULL,PRIMARY KEY(source,package));"
 "CREATE TABLE IF NOT EXISTS extension_client_storage(source TEXT NOT NULL,package TEXT NOT NULL,value TEXT NOT NULL,PRIMARY KEY(source,package));"
 "CREATE TABLE IF NOT EXISTS extension_dsh_recovery_reviews(source TEXT NOT NULL,package TEXT NOT NULL,"
 "version TEXT NOT NULL,digest TEXT NOT NULL,configuration TEXT NOT NULL,engine TEXT NOT NULL,PRIMARY KEY(source,package,version));"
 "CREATE TABLE IF NOT EXISTS extension_python(singleton INTEGER PRIMARY KEY CHECK(singleton=1),executable TEXT NOT NULL,desired INTEGER NOT NULL,managed_runtime_digest TEXT);"
 "CREATE TABLE IF NOT EXISTS extension_faults(id INTEGER PRIMARY KEY,source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,phase TEXT NOT NULL,error TEXT NOT NULL,created INTEGER NOT NULL DEFAULT(unixepoch()),platform TEXT,host TEXT,environment_generation INTEGER,call_id TEXT,stop_result TEXT,isolation_result TEXT,isolation_resolved INTEGER NOT NULL DEFAULT 0);"
 "CREATE TABLE IF NOT EXISTS extension_fault_holds(source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,PRIMARY KEY(source,package,version));"
 "CREATE TABLE IF NOT EXISTS extension_fault_details(fault INTEGER PRIMARY KEY REFERENCES extension_faults(id) ON DELETE CASCADE,diagnostic TEXT NOT NULL);"
 "CREATE TABLE IF NOT EXISTS extension_fault_package_digests("
 "fault INTEGER PRIMARY KEY REFERENCES extension_faults(id) ON DELETE CASCADE,digest TEXT NOT NULL);"
 "CREATE TRIGGER IF NOT EXISTS extension_fault_capture_package_digest AFTER INSERT ON extension_faults BEGIN "
 "INSERT INTO extension_fault_package_digests(fault,digest) "
 "SELECT new.id,v.digest FROM extension_versions v "
 "WHERE v.source=new.source AND v.package=new.package AND v.version=new.version "
 "AND length(v.digest)=64 AND v.digest NOT GLOB '*[^0-9a-f]*'; END;"
 "CREATE TABLE IF NOT EXISTS extension_fault_policy(singleton INTEGER PRIMARY KEY CHECK(singleton=1),legacy_through INTEGER NOT NULL,rotated_count INTEGER NOT NULL DEFAULT 0,capture_failures INTEGER NOT NULL DEFAULT 0);"
 "INSERT OR IGNORE INTO extension_fault_policy(singleton,legacy_through) SELECT 1,coalesce(max(id),0) FROM extension_faults;"
 "CREATE TABLE IF NOT EXISTS extension_fault_classification(singleton INTEGER PRIMARY KEY CHECK(singleton=1),"
 "revision INTEGER NOT NULL CHECK(revision>0),isolate_network INTEGER NOT NULL CHECK(isolate_network IN(0,1)),"
 "isolate_rate_limit INTEGER NOT NULL CHECK(isolate_rate_limit IN(0,1)));"
 "INSERT OR IGNORE INTO extension_fault_classification VALUES(1,1,0,0);"
 "CREATE TABLE IF NOT EXISTS extension_fault_capture_status(fault INTEGER PRIMARY KEY REFERENCES extension_faults(id) ON DELETE CASCADE,status TEXT NOT NULL CHECK(status IN('oversized','storage_failed','redacted')));"
 "CREATE TABLE IF NOT EXISTS extension_questions(call TEXT NOT NULL,id TEXT NOT NULL,question_hash TEXT NOT NULL,decision TEXT NOT NULL,created INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(call,id));"
 "CREATE TABLE IF NOT EXISTS extension_terminal_owners(id TEXT PRIMARY KEY,source TEXT NOT NULL,package TEXT NOT NULL,chat TEXT NOT NULL,instance TEXT NOT NULL,state TEXT NOT NULL);UPDATE extension_terminal_owners SET state='unknown' WHERE state='running';"
 "CREATE TABLE IF NOT EXISTS extension_requests(id TEXT PRIMARY KEY,call TEXT NOT NULL UNIQUE,source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,instance TEXT NOT NULL,surface TEXT NOT NULL,chat TEXT NOT NULL,native_session TEXT NOT NULL DEFAULT '',state TEXT NOT NULL DEFAULT 'running');"
 "CREATE TABLE IF NOT EXISTS extension_calls(id TEXT PRIMARY KEY,source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,method TEXT NOT NULL,args_hash TEXT NOT NULL,status TEXT NOT NULL,started INTEGER NOT NULL DEFAULT(unixepoch()),finished INTEGER,platform TEXT,host TEXT,environment_generation INTEGER);");
 const char *checks[]={
  "SELECT count(*) FROM pragma_table_info('extension_agent_jobs') WHERE name='effect_sequence'",
  "SELECT count(*) FROM pragma_table_info('extension_native_scopes') WHERE name='operation'",
  "SELECT count(*) FROM pragma_table_info('extension_bindings') WHERE name='runtime_instance'",
  "SELECT count(*) FROM pragma_table_info('extension_faults') WHERE name='platform'",
  "SELECT count(*) FROM pragma_table_info('extension_faults') WHERE name='host'",
  "SELECT count(*) FROM pragma_table_info('extension_faults') WHERE name='environment_generation'",
  "SELECT count(*) FROM pragma_table_info('extension_faults') WHERE name='call_id'",
  "SELECT count(*) FROM pragma_table_info('extension_faults') WHERE name='stop_result'",
  "SELECT count(*) FROM pragma_table_info('extension_faults') WHERE name='isolation_result'",
  "SELECT count(*) FROM pragma_table_info('extension_faults') WHERE name='isolation_resolved'",
  "SELECT count(*) FROM pragma_table_info('extension_calls') WHERE name='platform'",
  "SELECT count(*) FROM pragma_table_info('extension_calls') WHERE name='host'",
  "SELECT count(*) FROM pragma_table_info('extension_calls') WHERE name='environment_generation'",
  "SELECT count(*) FROM pragma_table_info('extension_calls') WHERE name='failure_category'",
  "SELECT count(*) FROM pragma_table_info('extension_python') WHERE name='managed_runtime_digest'"
 };
 const char *changes[]={
  "ALTER TABLE extension_agent_jobs ADD COLUMN effect_sequence INTEGER NOT NULL DEFAULT 0",
  "ALTER TABLE extension_native_scopes ADD COLUMN operation TEXT NOT NULL DEFAULT 'none'",
  "ALTER TABLE extension_bindings ADD COLUMN runtime_instance TEXT NOT NULL DEFAULT ''",
  "ALTER TABLE extension_faults ADD COLUMN platform TEXT",
  "ALTER TABLE extension_faults ADD COLUMN host TEXT",
  "ALTER TABLE extension_faults ADD COLUMN environment_generation INTEGER",
  "ALTER TABLE extension_faults ADD COLUMN call_id TEXT",
  "ALTER TABLE extension_faults ADD COLUMN stop_result TEXT",
  "ALTER TABLE extension_faults ADD COLUMN isolation_result TEXT",
  "ALTER TABLE extension_faults ADD COLUMN isolation_resolved INTEGER NOT NULL DEFAULT 0",
  "ALTER TABLE extension_calls ADD COLUMN platform TEXT",
  "ALTER TABLE extension_calls ADD COLUMN host TEXT",
  "ALTER TABLE extension_calls ADD COLUMN environment_generation INTEGER",
  "ALTER TABLE extension_calls ADD COLUMN failure_category TEXT",
  "ALTER TABLE extension_python ADD COLUMN managed_runtime_digest TEXT"
 };
 for(size_t i=0;ready&&i<sizeof checks/sizeof *checks;i++){
  sqlite3_stmt *q=prep(s,checks[i]);int rc=q?sqlite3_step(q):SQLITE_ERROR;
  int exists=rc==SQLITE_ROW?sqlite3_column_int(q,0):0;sqlite3_finalize(q);
  ready=rc==SQLITE_ROW&&(exists||sql(s,changes[i]));
 }
 if(ready)ready=client_data_migrate(s)&&sql(s,"CREATE INDEX IF NOT EXISTS extension_faults_unresolved ON extension_faults(source,package,version) WHERE " FAULT_UNRESOLVED);
 /* Recover only context recorded at admission. Recent calls, the present
  * environment and the current inventory cannot fill older history. */
 if(ready)ready=sql(s,"BEGIN IMMEDIATE");
 if(ready){
  if(!sql(s,
  "INSERT INTO extension_faults(source,package,version,phase,error,platform,host,environment_generation,call_id)"
  " SELECT source,package,version,'recovery','interrupted_invocation_unknown',platform,host,environment_generation,id"
  " FROM extension_calls WHERE status='running';"))
   fault_capture_failed(s,0,"storage_failed");
  /* A failed log capture must not stop a recoverable receipt settlement. */
  ready=!sqlite3_get_autocommit(s->db)&&sql(s,
  "UPDATE extension_versions SET quarantined=1,error='interrupted_invocation_unknown' WHERE EXISTS(SELECT 1 FROM extension_calls c WHERE c.status='running' AND c.source=extension_versions.source AND c.package=extension_versions.package AND c.version=extension_versions.version);"
  "UPDATE extension_bindings SET enabled=0 WHERE EXISTS(SELECT 1 FROM extension_calls c WHERE c.status='running' AND c.source=extension_bindings.source AND c.package=extension_bindings.package);"
  "UPDATE extension_calls SET status='unknown',finished=unixepoch() WHERE status='running';"
  "UPDATE extension_requests SET state='unknown' WHERE state='running';"
  "UPDATE extension_native_effects SET status='unknown' WHERE status='running';"
  "UPDATE extension_agent_jobs SET state='interrupted' WHERE state IN('preparing','admitted','ready');"
  "UPDATE extension_bindings SET runtime_instance='';")&&sql(s,"COMMIT");
  if(!ready)sql(s,"ROLLBACK");
 }
 if(ready)fault_rotate(s);
 ready=ready&&dl_switch_recover(s->db)&&compatibility_engine_schema(s)&&compat_storage_schema(s)&&dc_helpers_schema(s)&&state(s)!=NULL;
#if defined(__APPLE__)
 if(ready)sandbox_reclaim_inactive(s);
#endif
 return ready;
}
void *dc_extensions_scope_enter(dc_store *s){if(!s||(s->lock<0&&!s->extensions))return NULL;extension_state *e=state(s);if(e)extension_mutex_lock(&e->mutex);return e;}
void dc_extensions_scope_leave(void *scope){extension_state *e=scope;if(e)extension_mutex_unlock(&e->mutex);}
int dc_extensions_share(dc_store *owner,dc_store *worker){if(!owner||!worker||worker->extensions||!owner->directory||!worker->directory||strcmp(owner->directory,worker->directory))return 0;extension_state *e=dc_extensions_scope_enter(owner);if(!e)return 0;if(e->users==UINT_MAX){dc_extensions_scope_leave(e);return 0;}e->users++;worker->extensions=e;dc_extensions_scope_leave(e);return 1;}
void dc_extensions_close(dc_store *s){
 extension_state *e=s?s->extensions:NULL;if(!e)return;
 extension_mutex_lock(&e->mutex);s->extensions=NULL;
 if(--e->users){extension_mutex_unlock(&e->mutex);return;}
 /* The last reference may be an old identity released by the desktop. Its
  * store still owns the old worker and receipts until this close returns. */
 json_object_object_foreach(e->active,key,active){(void)key;pending_harvest(s,e->dsh,active,NULL);}
 dl_terminal_pool_close(e->terminals);sql(s,"UPDATE extension_terminal_owners SET state='stopped' WHERE state='running'");
 compat_clear_script_image(e);dc_worker_close(e->dsh);dc_worker_close(e->python_worker);sandbox_close_all(e);
 free(e->assets);free(e->managed_assets);free(e->node);free(e->python);
 json_object_put(e->observed_bundled_identity);json_object_put(e->active);
 extension_mutex_unlock(&e->mutex);extension_mutex_destroy(&e->mutex);free(e);
}
static J *environment(dc_store *s){sqlite3_stmt *q=prep(s,"SELECT desired,state,CASE WHEN state='outdated' AND desired=0 THEN coalesce((SELECT path FROM compatibility_candidate WHERE singleton=1),node) ELSE node END,generation,error FROM compatibility_environment");if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);return fail("storage_error");}J *o=json_object_new_object();json_object_object_add(o,"enabled",json_object_new_boolean(sqlite3_column_int(q,0)));json_object_object_add(o,"state",json_object_new_string((const char*)sqlite3_column_text(q,1)));json_object_object_add(o,"node",json_object_new_string((const char*)sqlite3_column_text(q,2)));json_object_object_add(o,"generation",json_object_new_int64(sqlite3_column_int64(q,3)));json_object_object_add(o,"error",json_object_new_string((const char*)sqlite3_column_text(q,4)));extension_state *e=state(s);
 int healthy=e&&dc_worker_alive(e->dsh);
 J *active=healthy?compat_live_identity(s,e):NULL;
 const char *baseline=str(active,"baseline");
 if(!baseline)baseline=e&&e->provider?e->provider->baseline:"DSH 适配器未装配";
 json_object_object_add(o,"healthy",json_object_new_boolean(healthy));
#ifdef __APPLE__
 /* 已迁移的资料在手动停用后仍绑定上次确认的身份。 */
 if(!healthy&&eq(str(o,"state"),"off")&&compat_active_profile(s)>0)
  json_object_object_add(o,"storedProfile",json_object_new_boolean(1));
#endif
 json_object_object_add(o,"baseline",json_object_new_string(baseline));
 json_object_put(active);sqlite3_finalize(q);return reply(1,NULL,o);}
static const char *gate_unlocked(dc_store *s,J *engines,const char *kind){
 extension_state *e=state(s);
 if(eq(kind,"engine-assets")){
  if(!e||!e->provider||!eq(str(engines,"host"),e->provider->engine))return "compatibility_asset_provider_unsupported";
  const char *version=str(engines,"dsh");
  int supported=e->supports_release?e->supports_release(version):eq(version,e->provider->version);
  return supported?NULL:"compatibility_asset_provider_unsupported";
 }
 if(!eq(str(engines,"dunlin"),"desktop@1"))return "unknown_dunlin_abi";
 const char *host=str(engines,"host");
 if(eq(kind,"theme")&&eq(host,"native-theme"))return NULL;
 if(eq(host,"node-dsh")){
  if(!e||!e->provider)return "dsh_adapter_not_built";
  int healthy=dc_worker_alive(e->dsh);
  J *active=healthy?compat_live_identity(s,e):NULL;
  int compatible=eq(str(engines,"dsh"),healthy?str(active,"engine"):e->provider->version);
  json_object_put(active);
  if(!compatible)return "dsh_version_unsupported";
  return healthy?NULL:"dsh_environment_not_ready";
 }
 if(eq(host,"python"))return e&&dc_worker_alive(e->python_worker)?NULL:"python_environment_not_ready";return "extension_host_unsupported";
}
static J *versions(dc_store *s,const char *source,const char *package){sqlite3_stmt *q=prep(s,"SELECT v.version,v.digest,v.manifest,(v.quarantined OR " FAULT_VERSION_BLOCKED("v") "),v.error FROM extension_versions v WHERE v.source=? AND v.package=? ORDER BY v.rowid DESC");if(!q)return NULL;bind(q,1,source);bind(q,2,package);J *a=json_object_new_array();int rc;while((rc=sqlite3_step(q))==SQLITE_ROW){J *o=json_object_new_object();json_object_object_add(o,"version",json_object_new_string((const char*)sqlite3_column_text(q,0)));json_object_object_add(o,"digest",json_object_new_string((const char*)sqlite3_column_text(q,1)));const char *raw=(const char*)sqlite3_column_text(q,2);J *manifest=dunlin_json_parse(raw,strlen(raw));json_object_object_add(o,"manifest",manifest);json_object_object_add(o,"quarantined",json_object_new_boolean(sqlite3_column_int(q,3)));const char *reason=extension_manifest_gate(s,manifest);if(sqlite3_column_int(q,3)){reason=(const char*)sqlite3_column_text(q,4);if(!reason||!*reason)reason="extension_quarantined";}else if(!reason)reason=dc_catalog_dependencies_error(s,source,manifest);if(!reason)reason=client_data_read(s,source,package,(const char*)sqlite3_column_text(q,1),manifest,NULL);json_object_object_add(o,"reason",json_object_new_string(reason?reason:""));json_object_array_add(a,o);}sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return NULL;}return a;}
static void host_fault(dc_store *,extension_state *,const char *,const char *);
static void bound_worker_fault(dc_store *,extension_state *,const char *,const char *,const char *);
static void sandbox_check_health(dc_store *,extension_state *);
static J *inventory(dc_store *s){extension_state *e=state(s);if(e&&e->dsh&&!dc_worker_alive(e->dsh))host_fault(s,e,"node-dsh","host_exited");if(e&&e->python_worker&&!dc_worker_alive(e->python_worker))host_fault(s,e,"python","host_exited");if(e)sandbox_check_health(s,e);sqlite3_stmt *q=prep(s,"SELECT source,package,version,enabled FROM extension_bindings ORDER BY package,source");if(!q)return fail("storage_error");J *a=json_object_new_array();int rc;while((rc=sqlite3_step(q))==SQLITE_ROW){const char *source=(const char*)sqlite3_column_text(q,0),*package=(const char*)sqlite3_column_text(q,1);J *o=json_object_new_object();json_object_object_add(o,"source",json_object_new_string(source));json_object_object_add(o,"package",json_object_new_string(package));json_object_object_add(o,"version",json_object_new_string((const char*)sqlite3_column_text(q,2)));json_object_object_add(o,"enabled",json_object_new_boolean(sqlite3_column_int(q,3)));J *vs=versions(s,source,package);if(!vs){json_object_put(o);json_object_put(a);sqlite3_finalize(q);return fail("storage_error");}json_object_object_add(o,"versions",vs);int active=sqlite3_column_int(q,3);J *chosen=NULL;for(size_t k=0;k<json_object_array_length(vs);k++){J *v=json_object_array_get_idx(vs,k);if(eq(str(v,"version"),(const char*)sqlite3_column_text(q,2)))chosen=v;}if(!chosen||json_object_get_boolean(get(chosen,"quarantined"))||*str(chosen,"reason"))active=0;char identity[65];package_identity(source,package,identity);json_object_object_add(o,"runtimeID",json_object_new_string(identity));extension_state *e=state(s);J *current=e?get(e->active,identity):NULL;if(!eq(str(get(get(chosen,"manifest"),"engines"),"host"),"native-theme")&&(!current||!eq(str(current,"version"),(const char*)sqlite3_column_text(q,2))))active=0;json_object_object_add(o,"active",json_object_new_boolean(active));json_object_array_add(a,o);}sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return fail("storage_error");}return reply(1,NULL,a);}
static int array_strings(J *m,const char *key,size_t limit){J *a=get(m,key);if(!json_object_is_type(a,json_type_array)||json_object_array_length(a)>limit)return 0;for(size_t i=0;i<json_object_array_length(a);i++)if(!json_object_is_type(json_object_array_get_idx(a,i),json_type_string))return 0;return 1;}
static int client_manifest_valid(J *manifest){
 if(!client_data_schema_valid(manifest))return 0;
 J *client=get(manifest,"client");if(!client)return 1;
 if(!eq(str(get(manifest,"engines"),"host"),"node-dsh")||!eq(str(client,"format"),"dsh-lazy-cjs@1")||!array_strings(client,"slots",5))return 0;
 J *slots=get(client,"slots");size_t count=json_object_array_length(slots);
 if(!count)return 0;
 for(size_t i=0;i<count;i++){
  const char *slot=json_object_get_string(json_object_array_get_idx(slots,i));
  if(!eq(slot,"conversation.composer.dock")&&!eq(slot,"conversation.chat.reasoning.body")
    &&!eq(slot,"settings.general.item")&&!eq(slot,"dunlin.workbench")&&!eq(slot,"shell.overlay"))return 0;
  for(size_t j=0;j<i;j++)if(eq(slot,json_object_get_string(json_object_array_get_idx(slots,j))))return 0;
 }
 const char *entry=str(client,"entry");return entry&&strlen(entry)>3&&eq(entry+strlen(entry)-3,".js");
}
static J *import_unlocked(dc_store *s,const char *source,const char *path,J *expected,char **catalog_content){
 J *snapshot=dc_package_snapshot(s,path),*manifest=get(snapshot,"manifest");if(!snapshot)return fail("unsafe_extension_directory");const char *package=str(manifest,"packageId"),*version=str(manifest,"version"),*kind=str(manifest,"kind"),*error="invalid_extension_manifest";
 if(catalog_content){
  const char *local=str(snapshot,"path");
  *catalog_content=local?strdup(local):NULL;
  if(!*catalog_content){error="out_of_memory";goto done;}
 }
 J *dependencies=get(manifest,"dependencies");
 int dependencies_valid=catalog_content?json_object_is_type(dependencies,json_type_array)&&json_object_array_length(dependencies)<=64:array_strings(manifest,"dependencies",64);
 if((expected&&!json_object_equal(expected,manifest))||!eq(str(manifest,"protocol"),"dunlin.extension")||json_object_get_int(get(manifest,"major"))!=1||!json_object_is_type(get(manifest,"major"),json_type_int)||!id(source)||!id(package)||!id(version)||(!eq(kind,"plugin")&&!eq(kind,"theme"))||!array_strings(manifest,"capabilities",64)||!array_strings(manifest,"requires",64)||!dependencies_valid)goto done;
 if(!sandbox_manifest_valid(manifest)){error="invalid_extension_permission_model";goto done;}
 error=extension_manifest_gate(s,manifest);if(error)goto done;
 if(!client_manifest_valid(manifest)){error="extension_client_unsupported";goto done;}
 if(get(manifest,"client")){char *bytes=dc_package_read_text(str(snapshot,"path"),get(snapshot,"files"),str(get(manifest,"client"),"entry"));if(!bytes){error="extension_client_invalid";goto done;}free(bytes);}

 J *requires=get(manifest,"requires");for(size_t i=0;i<json_object_array_length(requires);i++)if(!eq(json_object_get_string(json_object_array_get_idx(requires,i)),"dunlin.contributions@1")&&!(eq(json_object_get_string(json_object_array_get_idx(requires,i)),"dsh.theme.register@1")&&eq(str(get(manifest,"engines"),"host"),"node-dsh"))){error="extension_service_unsupported";goto done;}
 if(json_object_array_length(dependencies)){
  error=catalog_content?dc_catalog_dependencies_error(s,source,manifest):"dependencies_not_resolved";
  if(error)goto done;
 }
 sqlite3_stmt *q=prep(s,"SELECT digest FROM extension_versions WHERE source=? AND package=? AND version=?");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}int rc=q?sqlite3_step(q):SQLITE_ERROR;int identical=rc==SQLITE_ROW&&eq((const char*)sqlite3_column_text(q,0),str(snapshot,"digest"));sqlite3_finalize(q);if(rc==SQLITE_ROW&&!identical){error="immutable_extension_version_changed";goto done;}if(rc!=SQLITE_ROW&&rc!=SQLITE_DONE){error="storage_error";goto done;}
 q=prep(s,"INSERT OR IGNORE INTO extension_versions(source,package,version,digest,manifest,path,files) VALUES(?,?,?,?,?,?,?)");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,str(snapshot,"digest"));bind(q,5,json_object_to_json_string_ext(manifest,JSON_C_TO_STRING_PLAIN));bind(q,6,str(snapshot,"path"));bind(q,7,json_object_to_json_string_ext(get(snapshot,"files"),JSON_C_TO_STRING_PLAIN));}if(!step(q)){error="storage_error";goto done;}
 q=prep(s,"INSERT OR IGNORE INTO extension_bindings(source,package,version) VALUES(?,?,?)");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}error=step(q)?NULL:"storage_error";
 done:json_object_put(snapshot);return error?fail(error):catalog_content?reply(1,NULL,NULL):inventory(s);
}
static const char *fault_platform(void){
#if defined(__APPLE__)
 return "macos";
#elif defined(__linux__)
 return "linux";
#elif defined(_WIN32)
 return "windows";
#else
 return NULL;
#endif
}
/* Durable holds outlive log rotation and apply to the exact installed version. */
static int fault_version_held(dc_store *s,const char *source,const char *package,const char *version){
 sqlite3_stmt *q=prep(s,"SELECT EXISTS(SELECT 1 FROM extension_fault_holds WHERE source=?1 AND package=?2 AND version=?3)"
                        " OR EXISTS(SELECT 1 FROM extension_faults WHERE source=?1 AND package=?2 AND version=?3 AND " FAULT_UNRESOLVED ")");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
 int rc=q?sqlite3_step(q):SQLITE_ERROR;
 int blocked=rc==SQLITE_ROW?sqlite3_column_int(q,0):-1;
 sqlite3_finalize(q);
 return blocked;
}
static const char *isolate_fault_version(dc_store *s,const char *source,const char *package,const char *version,const char *error){
 sqlite3_stmt *q=prep(s,"UPDATE extension_versions SET quarantined=1,error=? WHERE source=? AND package=? AND version=?");
 if(q){bind(q,1,error);bind(q,2,source);bind(q,3,package);bind(q,4,version);}
 if(step(q)&&sqlite3_changes(s->db)==1)return "quarantined";
 q=prep(s,"INSERT OR IGNORE INTO extension_fault_holds(source,package,version) VALUES(?1,?2,?3)");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
 if(step(q)&&fault_version_held(s,source,package,version)==1)return "held";
 return "unconfirmed";
}
static void record_fault_stop(dc_store *s,sqlite3_int64 fault_id,const char *result){
 if(fault_id<=0)return;
 sqlite3_stmt *q=prep(s,"UPDATE extension_faults SET stop_result=?1 WHERE id=?2 AND stop_result IS NULL");
 if(q){bind(q,1,result);sqlite3_bind_int64(q,2,fault_id);}
 if(!step(q)||sqlite3_changes(s->db)!=1)fault_capture_failed(s,0,"storage_failed");
}
static int plugin_stop_confirmed(J *reply){
 return json_object_get_boolean(get(reply,"ok"))&&eq(str(get(reply,"data"),"state"),"inactive");
}
static int active_worker_contribution(extension_state *e,dc_worker *worker,J *item){
 const char *identity=str(item,"plugin");
 J *active=get(e->active,identity?identity:"");
 return active&&extension_worker(e,str(active,"host"),identity)==worker;
}
static sqlite3_int64 record_version_fault(dc_store *s,const char *source,const char *package,
 const char *version,const char *phase,const char *error,const char *host,const char *call){
 const char *isolation=isolate_fault_version(s,source,package,version,error);
 /* A matched admission supplies the fault context, even if its host has
  * already stopped or a newer environment has since been published. */
 sqlite3_stmt *q=prep(s,"INSERT INTO extension_faults(source,package,version,phase,error,platform,host,environment_generation,call_id,isolation_result)"
          " SELECT ?1,?2,?3,?4,?5,"
          " CASE WHEN admission.id IS NOT NULL THEN admission.platform ELSE nullif(?6,'') END,"
          " CASE WHEN admission.id IS NOT NULL THEN admission.host ELSE nullif(?7,'') END,"
          " CASE WHEN admission.id IS NOT NULL THEN admission.environment_generation"
          " WHEN ?7='node-dsh' THEN (SELECT generation FROM compatibility_environment WHERE singleton=1 AND generation>0) END,"
          " admission.id,?9 FROM (SELECT 1) LEFT JOIN extension_calls admission"
          " ON admission.id=?8 AND admission.source=?1 AND admission.package=?2 AND admission.version=?3");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,phase);bind(q,5,error);
  bind(q,6,fault_platform());bind(q,7,host);bind(q,8,call);bind(q,9,isolation);}
 if(!step(q)||sqlite3_changes(s->db)!=1){
  extension_state *e=state(s);
  if(e&&eq(isolation,"unconfirmed"))e->fault_isolation_unconfirmed=1;
  fault_capture_failed(s,0,"storage_failed");return 0;
 }
 sqlite3_int64 fault_id=sqlite3_last_insert_rowid(s->db);
 fault_rotate(s);
 return fault_id;
}
static sqlite3_int64 version_fault(dc_store *s,const char *source,const char *package,const char *version,const char *phase,const char *error){
 return record_version_fault(s,source,package,version,phase,error,NULL,NULL);
}
static sqlite3_int64 fault_with_context(dc_store *s,const char *source,const char *package,
 const char *version,const char *phase,const char *error,const char *host,const char *call){
 extension_state *e=state(s);char identity[65];package_identity(source,package,identity);
 J *active=e?json_object_get(get(e->active,identity)):NULL;
 if(!host&&eq(str(active,"version"),version))host=str(active,"host");
 if(e){dl_terminal_close_owner(e->terminals,identity);json_object_object_del(e->active,identity);}
 sqlite3_stmt *tq=prep(s,"UPDATE extension_terminal_owners SET state='faulted' WHERE source=? AND package=? AND state='running'");
 if(tq){bind(tq,1,source);bind(tq,2,package);}step(tq);
 sqlite3_stmt *q=prep(s,"UPDATE extension_bindings SET enabled=0 WHERE source=? AND package=?");
 if(q){bind(q,1,source);bind(q,2,package);}step(q);
 sqlite3_int64 recorded=record_version_fault(s,source,package,version,phase,error,host,call);
 json_object_put(active);
 return recorded;
}
static sqlite3_int64 fault(dc_store *s,const char *source,const char *package,const char *version,const char *phase,const char *error){
 return fault_with_context(s,source,package,version,phase,error,NULL,NULL);
}
static int record_invocation(dc_store *s,const char *call,const char *source,const char *package,
 const char *version,const char *method,const char *digest,const char *host){
 sqlite3_stmt *q=prep(s,"INSERT INTO extension_calls(id,source,package,version,method,args_hash,status,platform,host,environment_generation)"
                      " VALUES(?1,?2,?3,?4,?5,?6,'running',nullif(?7,''),nullif(?8,''),"
                      " CASE WHEN ?8='node-dsh' THEN (SELECT generation FROM compatibility_environment WHERE singleton=1 AND generation>0) END)");
 if(q){bind(q,1,call);bind(q,2,source);bind(q,3,package);bind(q,4,version);bind(q,5,method);
  bind(q,6,digest);bind(q,7,fault_platform());bind(q,8,host);}
 return step(q)&&sqlite3_changes(s->db)==1;
}
static void fault_diagnostic_text(dc_store *s,sqlite3_int64 fault_id,const char *text){
 if(fault_id<=0||!text||!*text)return;
 if(strlen(text)>FAULT_DIAGNOSTIC_BYTES){fault_capture_failed(s,fault_id,"oversized");return;}
 sqlite3_stmt *q=prep(s,"INSERT INTO extension_fault_details(fault,diagnostic) VALUES(?,?)");
 if(q){sqlite3_bind_int64(q,1,fault_id);bind(q,2,text);}
 if(!step(q))fault_capture_failed(s,fault_id,"storage_failed");
}
static void fault_diagnostic(dc_store *s,sqlite3_int64 fault_id,J *response){
 fault_diagnostic_text(s,fault_id,str(get(response,"data"),"diagnostic"));
}
/* Native WebViews only report a fixed exception category and an integral
 * line number. Apply the same rule to legacy client diagnostics on read. */
static int safe_client_diagnostic(const char *text){
 static const char *const kinds[]={"Error line ","TypeError line ","RangeError line ","ReferenceError line ","SyntaxError line "};
 if(!text)return 0;
 for(size_t i=0;i<sizeof kinds/sizeof *kinds;i++){
  size_t length=strlen(kinds[i]);
  if(strncmp(text,kinds[i],length))continue;
  size_t digits=strlen(text+length);
  return digits>0&&digits<=16&&strspn(text+length,"0123456789")==digits;
 }
 return 0;
}
static void fault_client_diagnostic(dc_store *s,sqlite3_int64 fault_id,J *request){
 J *raw=get(request,"diagnostic");
 if(!raw)return;
 int length=json_object_is_type(raw,json_type_string)?json_object_get_string_len(raw):-1;
 if(!length)return;
 if(length>FAULT_DIAGNOSTIC_BYTES){fault_capture_failed(s,fault_id,"oversized");return;}
 const char *text=str(request,"diagnostic");
 if(safe_client_diagnostic(text))fault_diagnostic_text(s,fault_id,text);
 else fault_capture_failed(s,fault_id,"redacted");
}
static char *native_admission(void *,const char *,const dc_hooks *);
static int native_jobs_revoke(dc_store *,const char *,const char *);
static int native_jobs_receipt(dc_store *,const char *,J *);
static int native_effects_settled(dc_store *,const char *);
static int native_settings_settled(dc_store *,const char *);
static J *worker_request(dc_store *s,dc_worker *worker,const char *method,J *params,const dc_hooks *hooks){extension_state *e=s->extensions;dc_worker_native_fn callback=e&&worker==e->dsh?native_admission:NULL;char *raw=dc_worker_call_native(worker,method,json_object_to_json_string_ext(params,JSON_C_TO_STRING_PLAIN),hooks,callback,s);J *result=raw?dunlin_json_parse(raw,strlen(raw)):NULL;dc_free(raw);return result;}

/* Persist lifecycle intent before calling user code. Configuration is hashed,
 * never copied into the audit record. A missing terminal write keeps the running
 * row so startup recovery quarantines instead of replaying a partial apply. */
static int lifecycle_begin_for_host(dc_store *s,const char *source,const char *package,
 const char *version,const char *host,J *request,char call[65]){
 char digest[65];const char *raw=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);dc_sha256(raw,strlen(raw),digest);
 sqlite3_stmt *q=prep(s,"SELECT lower(hex(randomblob(16)))");if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);return 0;}
 snprintf(call,65,"%s",sqlite3_column_text(q,0));sqlite3_finalize(q);
 const char *method=eq(str(request,"op"),"extensions.quiesce")?"plugins.quiesce":"plugins.bind";
 if(!record_invocation(s,call,source,package,version,method,digest,host)){call[0]=0;return 0;}
 return 1;
}
static int lifecycle_begin(dc_store *s,const char *source,const char *package,const char *version,J *request,char call[65]){
 char identity[65];package_identity(source,package,identity);
 extension_state *e=state(s);J *active=e?get(e->active,identity):NULL;
 const char *host=eq(str(active,"version"),version)?str(active,"host"):NULL;
 return lifecycle_begin_for_host(s,source,package,version,host,request,call);
}
static const char *ordinary_failure_category(const char *category){
 static const char *const categories[]={"network_unavailable","network_timeout","rate_limited","cancelled"};
 for(size_t i=0;i<sizeof categories/sizeof *categories;i++)if(eq(category,categories[i]))return categories[i];
 return NULL;
}
static int apply_fault_classification(dc_store *s,const char *category);
#include "extension_pending.inc"

static void package_integrity_fault(dc_store *s,extension_state *e,const char *identity,
 const char *source,const char *package,const char *version,const char *error){
 J *active=get(e->active,identity);
 if(!active){
  fault(s,source,package,version,"integrity",error);
  return;
 }
 if(!eq(str(active,"version"),version)){
  version_fault(s,source,package,version,"integrity",error);
  return;
 }

 json_object_get(active);
 const char *host=str(active,"host");
 dc_worker *worker=extension_worker(e,host,identity);
 int settled=pending_harvest(s,worker,active,NULL);
 if(!pending_close(s,source,package,str(active,"instance"),NULL,"unknown"))settled=0;
 sqlite3_int64 fault_id=fault_with_context(s,source,package,version,"integrity",error,host,NULL);
 int confirmed=0;
 if(fault_id>0&&settled&&dc_worker_alive(worker)){
  J *params=json_object_new_object();
  J *id_value=json_object_new_string(identity);
  if(params&&id_value&&!json_object_object_add(params,"id",id_value)){
   id_value=NULL;
   /* The package is faulted already. No native callback is needed for disposal. */
   char *raw=dc_worker_call(worker,"plugins.deactivate",json_object_to_json_string_ext(params,JSON_C_TO_STRING_PLAIN),NULL);
   J *reply=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
   confirmed=plugin_stop_confirmed(reply);
   json_object_put(reply);
   dc_free(raw);
  }
  json_object_put(id_value);
  json_object_put(params);
 }
 if(!confirmed)bound_worker_fault(s,e,host,identity,"integrity_stop_unconfirmed");
 else if(eq(host,SANDBOX_HOST))sandbox_slot_close(sandbox_lookup(e,identity));
 record_fault_stop(s,fault_id,confirmed?"deactivated":"host_closed");
 json_object_put(active);
}
/* Explicit engine stop/replacement differs from an unexpected host loss.
 * Read terminal receipts before the old worker stops. Desired plugin bindings
 * survive a clean environment stop. */
static int stop_dsh_environment(dc_store *s,extension_state *e){
 J *affected=json_object_new_array();json_object_object_foreach(e->active,key,value){(void)key;if(eq(str(value,"host"),"node-dsh"))json_object_array_add(affected,json_object_get(value));}
 int ok=1;
 for(size_t i=0;i<json_object_array_length(affected);i++){
  J *v=json_object_array_get_idx(affected,i);
  int revoked=native_jobs_revoke(s,str(v,"source"),str(v,"package"));
  if(!revoked)fault(s,str(v,"source"),str(v,"package"),str(v,"version"),"dispose","environment_job_revocation_unknown");
  ok=revoked&&ok;
  if(!pending_harvest(s,e->dsh,v,NULL)){json_object_put(affected);return 0;}
 }
 if(!sql(s,"UPDATE extension_bindings SET runtime_instance='' WHERE EXISTS(SELECT 1 FROM extension_versions v WHERE v.source=extension_bindings.source AND v.package=extension_bindings.package AND v.version=extension_bindings.version AND json_extract(v.manifest,'$.engines.host')='node-dsh')")){json_object_put(affected);return 0;}
 compat_clear_script_image(e);dc_worker_close(e->dsh);e->dsh=NULL;json_object_put(e->observed_bundled_identity);e->observed_bundled_identity=NULL;free(e->managed_assets);e->managed_assets=NULL;clear_host(e,"node-dsh");
 for(size_t i=0;i<json_object_array_length(affected);i++){
  J *v=json_object_array_get_idx(affected,i);const char *source=str(v,"source"),*package=str(v,"package"),*instance=str(v,"instance");int settled=pending_close(s,source,package,instance,NULL,"unknown");
  sqlite3_stmt *q=prep(s,"UPDATE extension_terminal_owners SET state='stopped' WHERE source=? AND package=? AND state='running'");if(q){bind(q,1,source);bind(q,2,package);}settled=step(q)&&settled;
  if(!settled){
   /* A failed cancelled receipt is never acknowledged as a clean stop.
    * Retain unknown where storage permits; otherwise startup recovery still
    * sees the unfinished original intent. Neither path grants a retry. */
   pending_close(s,source,package,instance,NULL,"unknown");
   sqlite3_int64 fault_id=fault(s,source,package,str(v,"version"),"dispose","environment_shutdown_receipt_unknown");J *response=json_object_new_object(),*data=json_object_new_object();json_object_object_add(response,"data",data);json_object_object_add(data,"diagnostic",json_object_new_string("The optional engine stopped, but its durable shutdown receipts could not be confirmed. Original operations are retained for review; no automatic replay is permitted."));fault_diagnostic(s,fault_id,response);json_object_put(response);
  }ok=settled&&ok;
 }
 json_object_put(affected);return ok;
}
static J *extension_saved_configuration(dc_store *s,const char *source,const char *package,const char *version,const char **error){
 sqlite3_stmt *saved=prep(s,"SELECT config FROM extension_configuration WHERE source=? AND package=? AND version=?");
 if(!saved){*error="storage_error";return NULL;}
 bind(saved,1,source);bind(saved,2,package);bind(saved,3,version);
 int row=sqlite3_step(saved);
 J *value=row==SQLITE_DONE?json_object_new_object():row==SQLITE_ROW&&sqlite3_column_bytes(saved,0)<=32768?
    dunlin_json_parse((const char*)sqlite3_column_text(saved,0),(size_t)sqlite3_column_bytes(saved,0)):NULL;
 sqlite3_finalize(saved);
 if(!json_object_is_type(value,json_type_object)){json_object_put(value);*error="invalid_extension_configuration";return NULL;}
 return value;
}
static void extension_normalize_configuration(const char *package,J *config){
 if(eq(package,"dsh-project-manager")&&json_object_is_type(config,json_type_object)&&!get(config,"projectSessionMode"))
  json_object_object_add(config,"projectSessionMode",json_object_new_string("inherit"));
}
static J *activate(dc_store *s,J *r,const dc_hooks *hooks){
 if(!sqlite3_get_autocommit(s->db))return fail("extension_transaction_busy");
 const char *source=str(r,"source"),*package=str(r,"package"),*version=str(r,"version");J *desired=get(r,"enabled");if(!id(source)||!id(package)||!id(version)||!json_object_is_type(desired,json_type_boolean))return fail("invalid_extension_binding");int enable=json_object_get_boolean(desired);
 if(enable&&!get(r,"config")){
  const char *error=NULL;J *value=extension_saved_configuration(s,source,package,version,&error);
  if(!value)return fail(error);
  json_object_object_add(r,"config",value);
 }
 extension_normalize_configuration(package,get(r,"config"));
 J *configuration=get(r,"config");if(configuration&&(!json_object_is_type(configuration,json_type_object)||strlen(json_object_to_json_string_ext(configuration,JSON_C_TO_STRING_PLAIN))>32768))return fail("invalid_extension_configuration");sqlite3_stmt *q=prep(s,"SELECT manifest,path,files,quarantined,digest FROM extension_versions WHERE source=? AND package=? AND version=?");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);return fail("extension_version_missing");}const char *raw=(const char*)sqlite3_column_text(q,0);J *manifest=dunlin_json_parse(raw,strlen(raw));char *path=strdup((const char*)sqlite3_column_text(q,1));raw=(const char*)sqlite3_column_text(q,2);J *files=dunlin_json_parse(raw,strlen(raw));int quarantined=sqlite3_column_int(q,3);char digest[65];snprintf(digest,sizeof digest,"%s",sqlite3_column_text(q,4));sqlite3_finalize(q);const char *error=NULL;char lifecycle[65]={0};int lifecycle_unknown=0;
 dc_worker *target=NULL;
 sandbox_slot candidate={0};
 sandbox_slot *slot=NULL;
 char fault_host[32]={0};
 const char *transition=NULL;
 char identity[65],canonical[PATH_MAX];package_identity(source,package,identity);
 extension_state *e=state(s);if(!e){error="out_of_memory";goto done;}if(enable&&!eq(str(get(manifest,"engines"),"host"),"native-theme")&&!json_object_get_boolean(get(r,"acceptHostPermissions"))){error="host_permission_confirmation_required";goto done;}if(enable&&(quarantined||e->fault_isolation_unconfirmed||fault_version_held(s,source,package,version)!=0)){error="extension_quarantined";goto done;}if(enable&&(error=extension_manifest_gate(s,manifest)))goto done;if(enable&&(error=dc_catalog_dependencies_error(s,source,manifest)))goto done;if(enable&&!dc_package_verify(path,files)){
  error="extension_integrity_failed";
  package_integrity_fault(s,e,identity,source,package,version,error);
  goto done;
 }
 if(enable&&(error=client_data_read(s,source,package,digest,manifest,NULL)))goto done;
 const char *host=str(get(manifest,"engines"),"host");
 int sandboxed=sandbox_requested(manifest);
#if defined(__APPLE__)
 if(enable&&eq(host,"node-dsh")&&(error=recovery_review_gate(s,e,source,package,version,digest,configuration,NULL)))goto done;
 int trusted_review=enable&&!sandboxed&&eq(host,"python")?recovery_review_exists(s,source,package,version):0;
 if(trusted_review<0){error="storage_error";goto done;}
 if(trusted_review){
  char python_version[33];
  error=probe_trusted_python(s,e,python_version,hooks);
  if(error){if(!eq(error,"cancelled"))error="extension_recovery_review_changed";goto done;}
  error=recovery_review_gate(s,e,source,package,version,digest,configuration,e->python_runtime_digest);
  if(error)goto done;
 }
#endif
 if(enable&&sandboxed){
  if((error=sandbox_platform_reason()))goto done;
  slot=sandbox_available(e,identity);
  if(!slot){error="extension_sandbox_limit";goto done;}
  error=sandbox_start(s,e,identity,path,files,canonical,hooks,&candidate);
  if(error)goto done;
#if defined(__APPLE__)
  error=recovery_review_gate(s,e,source,package,version,digest,configuration,candidate.guest_assets_sha256);
  if(error)goto done;
#endif
  target=candidate.worker;
 }else if(!sandboxed){
  target=extension_worker(e,host,identity);
 }
 J *current=get(e->active,identity);
 const char *current_host=str(current,"host");
 dc_worker *previous=current?extension_worker(e,current_host,identity):!sandboxed?target:NULL;
 if(previous||target){
  /* A host-changing lifecycle may reach either worker. Its admission
   * records a host only when the transition stays on one known host. */
  const char *target_host=sandboxed?SANDBOX_HOST:host;
  const char *previous_host=previous?(current_host?current_host:target_host):NULL;
  const char *next_host=enable&&target?target_host:NULL;
  const char *lifecycle_host=!previous_host?next_host:
      (!next_host||eq(previous_host,next_host)?previous_host:NULL);
  if(!lifecycle_begin_for_host(s,source,package,version,lifecycle_host,r,lifecycle)){error="invocation_audit_unavailable";goto done;}
  if(enable&&current&&previous&&target&&!eq(str(current,"version"),version)){
   if(!dl_switch_begin(s->db,lifecycle,source,package,current,version,configuration)){error="extension_switch_audit_unavailable";goto done;}
   transition=lifecycle;
  }
  if(!native_jobs_revoke(s,source,package)){error="native_agent_revocation_unavailable";goto done;}
  J *args=json_object_new_object();
  json_object_object_add(args,"id",json_object_new_string(identity));
  snprintf(fault_host,sizeof fault_host,"%s",current_host?current_host:host?host:"");
  if(previous){
   if(!pending_harvest(s,previous,current,NULL)){json_object_put(args);error="extension_pending_receipt_unavailable";goto done;}
   if(!dl_switch_stage(s->db,transition,0,"running")){json_object_put(args);error="extension_switch_audit_unavailable";goto done;}
   J *deactivated=worker_request(s,previous,"plugins.deactivate",args,hooks);
   if(!dl_switch_stage(s->db,transition,0,switch_effect(deactivated))){
    json_object_put(deactivated);json_object_put(args);lifecycle_unknown=1;error="extension_switch_finalization_failed";goto done;
   }
   if(!plugin_stop_confirmed(deactivated)){
    lifecycle_unknown=!deactivated||eq(str(deactivated,"effectState"),"unknown");
    json_object_put(deactivated);json_object_put(args);
    error="extension_dispose_failed";
    const char *stopping_version=str(current,"version");
    sqlite3_int64 fault_id=fault_with_context(s,source,package,stopping_version,"dispose",error,fault_host,
                        eq(stopping_version,version)?lifecycle:NULL);
    bound_worker_fault(s,e,fault_host,identity,"plugin_stop_unconfirmed");
    record_fault_stop(s,fault_id,"host_closed");
    goto done;
   }
   json_object_put(deactivated);
  }
  dl_terminal_close_owner(e->terminals,identity);
  sqlite3_stmt *tq=prep(s,"UPDATE extension_terminal_owners SET state='stopped' WHERE source=? AND package=? AND state='running'");
  if(tq){bind(tq,1,source);bind(tq,2,package);}
  if(!step(tq)){json_object_put(args);error="terminal_disposal_audit_unavailable";lifecycle_unknown=1;goto done;}
  if(!pending_close(s,source,package,str(current,"instance"),NULL,eq(current_host,"node-dsh")?"unknown":"cancelled_effects_possible")){json_object_put(args);error="invocation_finalization_failed";lifecycle_unknown=1;goto done;}
  if(!switch_suspend_binding(s,transition,source,package,str(current,"instance"))){
   json_object_put(args);error="extension_switch_finalization_failed";lifecycle_unknown=1;goto done;
  }
  if(eq(current_host,SANDBOX_HOST))sandbox_slot_close(sandbox_lookup(e,identity));
  json_object_object_del(e->active,identity);
  if(enable){
   snprintf(fault_host,sizeof fault_host,"%s",sandboxed?SANDBOX_HOST:host?host:"");
   json_object_object_add(args,"root",json_object_new_string(sandboxed?canonical:path));
   json_object_object_add(args,"entry",json_object_new_string(str(manifest,"entry")?str(manifest,"entry"):"index.ts"));
   json_object_object_add(args,"config",json_object_get(configuration));
#if defined(__APPLE__)
   /* 固定路由适配只认已校验的完整安装包，不从插件配置或调用参数取摘要。 */
   if(eq(host,"node-dsh"))json_object_object_add(args,"packageDigest",json_object_new_string(digest));
#endif
   if(!dl_switch_stage(s->db,transition,1,"running")){json_object_put(args);error="extension_switch_audit_unavailable";goto done;}
   J *activated=worker_request(s,target,"plugins.activate",args,hooks);
   if(!dl_switch_stage(s->db,transition,1,switch_effect(activated))){
    json_object_put(activated);json_object_put(args);lifecycle_unknown=1;error="extension_switch_finalization_failed";goto done;
   }
   if(!activated||!json_object_get_boolean(get(activated,"ok"))){
    lifecycle_unknown=!activated||eq(str(activated,"effectState"),"unknown");error="extension_activation_failed";
    sqlite3_int64 fault_id=fault_with_context(s,source,package,version,"activate",error,fault_host,lifecycle);
    fault_diagnostic(s,fault_id,activated);
   }
   json_object_put(activated);
  }
  json_object_put(args);
  if(error)goto done;
 }

 int persisted=sql(s,"BEGIN IMMEDIATE");
 if(persisted&&enable){q=prep(s,"INSERT INTO extension_configuration(source,package,version,config) VALUES(?,?,?,?) ON CONFLICT(source,package,version) DO UPDATE SET config=excluded.config");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,configuration?json_object_to_json_string_ext(configuration,JSON_C_TO_STRING_PLAIN):"{}");}persisted=step(q);}
 if(persisted){q=prep(s,"UPDATE extension_bindings SET version=?,enabled=?,runtime_instance=? WHERE source=? AND package=?");if(q){bind(q,1,version);sqlite3_bind_int(q,2,enable);bind(q,3,enable?lifecycle:"");bind(q,4,source);bind(q,5,package);}persisted=step(q);}
#if defined(__APPLE__)
 if(persisted&&enable&&(sandboxed||eq(host,"node-dsh")||trusted_review))
  persisted=recovery_review_clear(s,source,package,version);
#endif
 if(!sql(s,persisted?"COMMIT":"ROLLBACK")){sql(s,"ROLLBACK");persisted=0;}
 if(!persisted){lifecycle_unknown=1;error="storage_error";if(target&&enable){J *args=json_object_new_object();json_object_object_add(args,"id",json_object_new_string(identity));J *result=worker_request(s,target,"plugins.deactivate",args,NULL);json_object_put(result);json_object_put(args);}}
 if(!error){if(candidate.worker){memcpy(candidate.identity,identity,sizeof candidate.identity);*slot=candidate;candidate=(sandbox_slot){0};}json_object_object_del(e->active,identity);if(enable){J *a=json_object_new_object();json_object_object_add(a,"instance",json_object_new_string(lifecycle));json_object_object_add(a,"source",json_object_new_string(source));json_object_object_add(a,"package",json_object_new_string(package));json_object_object_add(a,"version",json_object_new_string(version));json_object_object_add(a,"host",json_object_new_string(sandboxed?SANDBOX_HOST:host));json_object_object_add(e->active,identity,a);}}
 done:
 if(lifecycle[0]){
  if(!finish_lifecycle(s,lifecycle,transition,lifecycle_unknown,error)){lifecycle_unknown=1;error="lifecycle_finalization_failed";}
  if(lifecycle_unknown){
   fault_with_context(s,source,package,version,"lifecycle",error?error:"lifecycle_effect_unknown",fault_host,lifecycle);
   bound_worker_fault(s,e,fault_host,identity,"lifecycle_effect_unknown");
  }
 }
 sandbox_slot_close(&candidate);
 free(path);json_object_put(manifest);json_object_put(files);return error?fail(error):inventory(s);
}
/* Stop before removing bindings; keep forensic call/fault history. */
static J *uninstall(dc_store *s,J *r,const dc_hooks *hooks){
 const char *source=str(r,"source"),*package=str(r,"package");
 if(!id(source)||!id(package))return fail("invalid_extension_reference");
 if(!sqlite3_get_autocommit(s->db))return fail("extension_transaction_busy");
 sqlite3_stmt *q=prep(s,"SELECT version FROM extension_bindings WHERE source=? AND package=?");if(q){bind(q,1,source);bind(q,2,package);}int rc=q?sqlite3_step(q):SQLITE_ERROR;
 char *version=rc==SQLITE_ROW?strdup((const char*)sqlite3_column_text(q,0)):NULL;sqlite3_finalize(q);
 if(!version)return fail(rc==SQLITE_DONE?"extension_version_missing":"storage_error");
 J *request=json_object_new_object();json_object_object_add(request,"source",json_object_new_string(source));json_object_object_add(request,"package",json_object_new_string(package));json_object_object_add(request,"version",json_object_new_string(version));json_object_object_add(request,"enabled",json_object_new_boolean(0));free(version);
 J *stopped=activate(s,request,hooks);json_object_put(request);int ok=stopped&&json_object_get_boolean(get(stopped,"ok"));json_object_put(stopped);if(!ok)return fail("extension_uninstall_stop_failed");
 J *paths=json_object_new_array(),*archives=json_object_new_array();
 int cleaned=0;
 if(!paths||!archives)goto done;
 const char *reads[]={"SELECT DISTINCT path FROM extension_versions WHERE source=? AND package=?",
                     "SELECT DISTINCT path FROM catalog_packages WHERE 'catalog:'||source=? AND package=?"};
 J *lists[]={paths,archives};
 for(size_t i=0;i<sizeof reads/sizeof *reads;i++){
  q=prep(s,reads[i]);
  if(q){bind(q,1,source);bind(q,2,package);}
  int scanned=SQLITE_ERROR;
  while(q&&(scanned=sqlite3_step(q))==SQLITE_ROW){
   J *path=json_object_new_string((const char*)sqlite3_column_text(q,0));
   if(!path||json_object_array_add(lists[i],path)){json_object_put(path);scanned=SQLITE_ERROR;break;}
  }
  sqlite3_finalize(q);
  if(scanned!=SQLITE_DONE)goto done;
 }
 if(!sql(s,"BEGIN IMMEDIATE"))goto done;
 const char *queries[]={"DELETE FROM extension_presentations WHERE source=? AND package=?",
  "DELETE FROM extension_client_storage WHERE source=? AND package=?",
  "DELETE FROM extension_dsh_recovery_reviews WHERE source=? AND package=?",
  "DELETE FROM compatibility_storage_snapshots WHERE source=? AND package=?",
  "DELETE FROM extension_configuration WHERE source=? AND package=?",
  "DELETE FROM extension_bindings WHERE source=? AND package=?",
  "DELETE FROM extension_versions WHERE source=? AND package=?",
  "DELETE FROM catalog_packages WHERE 'catalog:'||source=? AND package=?"};
 for(size_t i=0;i<sizeof queries/sizeof *queries;i++){
  q=prep(s,queries[i]);
  if(q){bind(q,1,source);bind(q,2,package);}
  if(!step(q)){sql(s,"ROLLBACK");goto done;}
 }
 if(!sql(s,"COMMIT")){sql(s,"ROLLBACK");goto done;}
 cleaned=1;
 for(size_t i=0;i<json_object_array_length(paths);i++)
  if(!dc_package_collect(s,json_object_get_string(json_object_array_get_idx(paths,i))))cleaned=0;
 for(size_t i=0;i<json_object_array_length(archives);i++)
  if(!dc_catalog_collect_archive(s,json_object_get_string(json_object_array_get_idx(archives,i))))cleaned=0;
 dc_extensions_enforce(s,hooks);
 json_object_put(paths);json_object_put(archives);
 return cleaned?inventory(s):fail("extension_removed_cache_cleanup_failed");
done:
 json_object_put(paths);json_object_put(archives);
 return fail("storage_error");
}
static void host_fault(dc_store *s,extension_state *e,const char *host,const char *code){
 J *affected=json_object_new_array();json_object_object_foreach(e->active,key,value){(void)key;if(eq(str(value,"host"),host))json_object_array_add(affected,json_object_get(value));}
 if(eq(host,"node-dsh")){compat_clear_script_image(e);dc_worker_close(e->dsh);e->dsh=NULL;json_object_put(e->observed_bundled_identity);e->observed_bundled_identity=NULL;free(e->managed_assets);e->managed_assets=NULL;sql(s,"UPDATE compatibility_environment SET state='faulted',error='host_unavailable'");}else{dc_worker_close(e->python_worker);e->python_worker=NULL;}
 for(size_t i=0;i<json_object_array_length(affected);i++){
  J *v=json_object_array_get_idx(affected,i);
  pending_close(s,str(v,"source"),str(v,"package"),str(v,"instance"),NULL,"unknown");
  sqlite3_int64 fault_id=fault_with_context(s,str(v,"source"),str(v,"package"),str(v,"version"),"host",code,host,NULL);
  record_fault_stop(s,fault_id,"host_closed");
 }
 json_object_put(affected);
}
static void bound_worker_fault_for_call(dc_store *s,extension_state *e,const char *host,
 const char *identity,const char *code,const char *call){
 if(!host||!*host)return;
 /* A shared worker's loss is not attributable to the caller that noticed it. */
 if(!eq(host,SANDBOX_HOST)){host_fault(s,e,host,code);return;}
 J *record=json_object_get(get(e->active,identity));
 sandbox_slot_close(sandbox_lookup(e,identity));
 if(record){
  const char *source=str(record,"source"),*package=str(record,"package"),*version=str(record,"version");
  pending_close(s,source,package,str(record,"instance"),NULL,"unknown");
  sqlite3_int64 fault_id=fault_with_context(s,source,package,version,"host",code,host,call);
  record_fault_stop(s,fault_id,"host_closed");
  json_object_put(record);
 }
}
static void bound_worker_fault(dc_store *s,extension_state *e,const char *host,const char *identity,const char *code){
 bound_worker_fault_for_call(s,e,host,identity,code,NULL);
}
static void sandbox_check_health(dc_store *s,extension_state *e){
 for(size_t i=0;i<EXTENSION_SANDBOX_LIMIT;i++){
  sandbox_slot *slot=&e->isolated[i];
  if(slot->worker&&!dc_worker_alive(slot->worker))
   bound_worker_fault(s,e,SANDBOX_HOST,slot->identity,"host_exited");
 }
}
static void switch_rollback_uncertain(dc_store *s,const char *source,const char *package,const char *version){
 extension_state *e=state(s);
 char identity[65],host[32];package_identity(source,package,identity);
 const char *selected=e?str(get(e->active,identity),"host"):NULL;
 snprintf(host,sizeof host,"%s",selected?selected:"");
 fault(s,source,package,version,"rollback","extension_rollback_finalization_failed");
 if(e)bound_worker_fault(s,e,host,identity,"extension_rollback_finalization_failed");
}
static J *configuration_request(dc_store *s,J *r){
 const char *source=str(r,"source"),*package=str(r,"package"),*version=str(r,"version");if(!id(source)||!id(package)||!id(version))return fail("invalid_extension_reference");
 sqlite3_stmt *q=prep(s,"SELECT coalesce(c.config,'{}') FROM extension_versions v LEFT JOIN extension_configuration c ON c.source=v.source AND c.package=v.package AND c.version=v.version WHERE v.source=? AND v.package=? AND v.version=?");if(!q)return fail("storage_error");bind(q,1,source);bind(q,2,package);bind(q,3,version);int row=sqlite3_step(q);J *value=NULL;char hash[65]="";
 if(row==SQLITE_ROW&&sqlite3_column_bytes(q,0)<=32768){const char *raw=(const char*)sqlite3_column_text(q,0);value=dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,0));dc_sha256(raw,strlen(raw),hash);}sqlite3_finalize(q);if(!json_object_is_type(value,json_type_object)){json_object_put(value);return fail(row==SQLITE_DONE?"extension_version_missing":"invalid_extension_configuration");}
 char identity[65];package_identity(source,package,identity);extension_state *e=state(s);J *active=e?get(e->active,identity):NULL;int running=active&&eq(str(active,"version"),version);
 if(eq(str(r,"op"),"extensions.config.save")){
  J *config=get(r,"config");const char *expected=str(r,"expectedHash");if(running){json_object_put(value);return fail("extension_configuration_requires_disable");}
  if(!expected||strcmp(expected,hash)){json_object_put(value);return fail("extension_configuration_changed");}
  if(!json_object_is_type(config,json_type_object)||strlen(json_object_to_json_string_ext(config,JSON_C_TO_STRING_PLAIN))>32768){json_object_put(value);return fail("invalid_extension_configuration");}
  const char *raw=json_object_to_json_string_ext(config,JSON_C_TO_STRING_PLAIN);q=prep(s,"INSERT INTO extension_configuration(source,package,version,config) VALUES(?,?,?,?) ON CONFLICT(source,package,version) DO UPDATE SET config=excluded.config");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,raw);}if(!step(q)){json_object_put(value);return fail("storage_error");}json_object_put(value);value=json_object_get(config);dc_sha256(raw,strlen(raw),hash);
 }
 J *out=json_object_new_object();json_object_object_add(out,"config",value);json_object_object_add(out,"hash",json_object_new_string(hash));json_object_object_add(out,"active",json_object_new_boolean(running));return reply(1,NULL,out);
}
#include "extension_presentation.inc"
#include "extension_public_commands.inc"
#include "extension_client_summary.inc"
static J *client_storage(dc_store *s,J *r){
 const char *source=str(r,"source"),*package=str(r,"package"),*version=str(r,"version");
 if(!id(source)||!id(package)||!id(version))return fail("invalid_client_storage_owner");
 char identity[65];package_identity(source,package,identity);
 extension_state *e=state(s);J *active=e?get(e->active,identity):NULL;
 if(!active||!eq(version,str(active,"version")))return fail("stale_client_storage");
 if(get(r,"instance")&&!eq(str(r,"instance"),str(active,"instance")))return fail("extension_instance_changed");

 int write=eq(str(r,"op"),"extensions.clientStorage.write");
 J *value=get(r,"value");
 const char *payload=NULL;
 if(write){
  if(!json_object_is_type(value,json_type_object)||json_object_object_length(value)>128)return fail("client_storage_limit");
  payload=json_object_to_json_string_ext(value,JSON_C_TO_STRING_PLAIN);
  if(strlen(payload)>32768)return fail("client_storage_limit");
  json_object_object_foreach(value,key,item){
   if(strlen(key)>256||!json_object_is_type(item,json_type_string)||json_object_get_string_len(item)>8192||
      (size_t)json_object_get_string_len(item)!=strlen(json_object_get_string(item)))return fail("invalid_client_storage_value");
  }
  if(!sqlite3_get_autocommit(s->db)||!sql(s,"BEGIN IMMEDIATE"))return fail("extension_client_data_unavailable");
 }
 sqlite3_stmt *q=prep(s,"SELECT digest,manifest FROM extension_versions WHERE source=? AND package=? AND version=?");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
 char digest[65]="";
 J *manifest=NULL;
 if(q&&sqlite3_step(q)==SQLITE_ROW){
  snprintf(digest,sizeof digest,"%s",sqlite3_column_text(q,0));
  manifest=dunlin_json_parse((const char*)sqlite3_column_text(q,1),(size_t)sqlite3_column_bytes(q,1));
 }
 sqlite3_finalize(q);
 J *saved=NULL;
 /* 终端按已审核的版本做增量更新，在同一个写事务内复核旧内容。
  * 页面原有的整表写入仍走同一兼容性和完整性检查。 */
 int guarded=write&&json_object_object_get_ex(r,"expectedHash",NULL);
 const char *error=client_data_read(s,source,package,digest,manifest,write&&!guarded?NULL:&saved);
 if(guarded){
  char before[65];
  if(!error&&(!client_value_hash(saved,before)||!eq(str(r,"expectedHash"),before)))
   error="extension_client_storage_changed";
  json_object_put(saved);saved=NULL;
 }
 if(write&&!error){
  char data_sha[65];dc_sha256(payload,strlen(payload),data_sha);
  q=prep(s,"INSERT INTO extension_client_storage(source,package,value,writer_digest,data_schema,data_sha256)"
    " VALUES(?,?,?,?,?,?) ON CONFLICT(source,package) DO UPDATE SET value=excluded.value,"
    "writer_digest=excluded.writer_digest,data_schema=excluded.data_schema,data_sha256=excluded.data_sha256");
  if(q){
   const char *schema=str(manifest,"clientDataSchema");
   bind(q,1,source);bind(q,2,package);bind(q,3,payload);bind(q,4,digest);
   if(schema)bind(q,5,schema);else sqlite3_bind_null(q,5);
   bind(q,6,data_sha);
  }
  if(!step(q)||sqlite3_changes(s->db)!=1||!sql(s,"COMMIT"))error="extension_client_data_unavailable";
 }
 json_object_put(manifest);
 if(write&&error)sql(s,"ROLLBACK");
 return error?fail(error):reply(1,NULL,write?json_object_get(value):saved);
}
static J *model_tools(dc_store *s,const dc_hooks *hooks){
 extension_state *e=state(s);J *out=json_object_new_array();
 if(!out)return fail("extension_tool_inventory_unavailable");
 if(!e||!dc_worker_alive(e->dsh))return reply(1,NULL,out);
 J *params=json_object_new_object();
 J *response=params?worker_request(s,e->dsh,"plugins.tools",params,hooks):NULL;
 json_object_put(params);
 J *rows=get(response,"data");
 if(!json_object_get_boolean(get(response,"ok"))||!json_object_is_type(rows,json_type_array)){json_object_put(response);json_object_put(out);return fail("extension_tool_inventory_unavailable");}
 for(size_t i=0;i<json_object_array_length(rows)&&i<128;i++){
  J *row=json_object_array_get_idx(rows,i),*active=get(e->active,str(row,"plugin")?str(row,"plugin"):"");if(!active)continue;
  sqlite3_stmt *q=prep(s,"SELECT v.digest,coalesce(c.config,'{}') FROM extension_versions v LEFT JOIN extension_configuration c ON c.source=v.source AND c.package=v.package AND c.version=v.version WHERE v.source=? AND v.package=? AND v.version=? AND v.quarantined=0");if(q){bind(q,1,str(active,"source"));bind(q,2,str(active,"package"));bind(q,3,str(active,"version"));}
  if(q&&sqlite3_step(q)==SQLITE_ROW){
   /* The parsed Worker response owns fresh rows. Retain only admitted ones. */
   const char *digest=(const char*)sqlite3_column_text(q,0);
   const char *config=(const char*)sqlite3_column_text(q,1);
   char config_hash[65];
   if(config)dc_sha256(config,strlen(config),config_hash);
   int ok=digest&&config&&put(row,"digest",json_object_new_string(digest))&&
       put(row,"configurationHash",json_object_new_string(config_hash));
   const char *keys[]={"source","package","version"};
   for(size_t n=0;ok&&n<3;n++)ok=put(row,keys[n],json_object_get(get(active,keys[n])));
   if(ok&&json_object_array_add(out,json_object_get(row))){
    json_object_put(row);
    ok=0;
   }
   if(!ok){
    sqlite3_finalize(q);json_object_put(response);json_object_put(out);
    return fail("extension_tool_inventory_unavailable");
   }
  }
  sqlite3_finalize(q);
 }
 json_object_put(response);return reply(1,NULL,out);
}
#include "extension_market.inc"
static J *invocation_reply(int success,const char *error,J *result,const char *effect){
 J *out=reply(success,error,result);
 if(!success)json_object_object_add(out,"effectState",json_object_new_string(effect));
 return out;
}
static void mark_invocation_unknown(dc_store *s,const char *call){
 sqlite3_stmt *q=prep(s,"UPDATE extension_calls SET status='unknown',finished=unixepoch() WHERE id=?");
 if(q)bind(q,1,call);
 step(q);
}
static J *native_receipt_fault(dc_store *s,extension_state *e,dc_worker *worker,const char *source,const char *package,const char *version,const char *host,const char *identity,const char *call,const char *error){
 sqlite3_stmt *q=prep(s,"UPDATE extension_native_effects SET status='unknown' WHERE call=? AND status='running'");if(q)bind(q,1,call);step(q);
 q=prep(s,"UPDATE extension_native_settings SET status='unknown' WHERE call=? AND status='pending'");if(q)bind(q,1,call);step(q);
 mark_invocation_unknown(s,call);
 native_jobs_revoke(s,source,package);pending_close(s,source,package,str(get(e->active,identity),"instance"),NULL,"unknown");
 sqlite3_int64 fault_id=fault_with_context(s,source,package,version,"native",error,host,call);
 char note[256];snprintf(note,sizeof note,"Native receipt is unknown for call %.32s. Partial effects are retained; execution is disabled and must not be retried automatically.",call);
 J *diagnostic=json_object_new_object(),*detail=json_object_new_object();json_object_object_add(diagnostic,"data",detail);json_object_object_add(detail,"diagnostic",json_object_new_string(note));fault_diagnostic(s,fault_id,diagnostic);json_object_put(diagnostic);
 J *params=json_object_new_object();json_object_object_add(params,"id",json_object_new_string(identity));J *stopped=worker_request(s,worker,"plugins.deactivate",params,NULL);json_object_put(params);
 int cleaned=stopped&&json_object_get_boolean(get(stopped,"ok"));json_object_put(stopped);if(!cleaned)bound_worker_fault(s,e,host,identity,"native_receipt_cleanup_failed");else if(eq(host,SANDBOX_HOST))sandbox_slot_close(sandbox_lookup(e,identity));return invocation_reply(0,error,NULL,"unknown");
}
static const char *extension_dependency_status(dc_store *s,const char *source,sqlite3_stmt *q,int column){
 if(!source||strncmp(source,"catalog:",8))return NULL;
 const char *raw=(const char*)sqlite3_column_text(q,column);
 J *manifest=raw?dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,column)):NULL;
 const char *error=manifest?dc_catalog_dependencies_error(s,source,manifest):"invalid_catalog_dependency";
 json_object_put(manifest);
 return error;
}
int dc_extension_strategy_pin_read(dc_store *s,J *reference,dc_extension_strategy_pin *out){
 const char *source=str(reference,"source"),*package=str(reference,"package"),*version=str(reference,"version");
 if(!id(source)||!id(package)||!id(version)||!out)return 0;
 extension_state *e=s->extensions;
 if(!e)return 0;
 char identity[65];
 package_identity(source,package,identity);
 J *active=get(e->active,identity);
 const char *instance=str(active,"instance"),*host=str(active,"host");
 dc_worker *worker=extension_worker(e,host,identity);
 if(!instance||!*instance||strlen(instance)>=sizeof out->instance||
    !eq(str(active,"version"),version)||!dc_worker_alive(worker))return 0;
 sqlite3_stmt *q=prep(s,"SELECT v.manifest,v.digest,coalesce(c.config,'{}') FROM extension_bindings b"
     " JOIN extension_versions v USING(source,package,version)"
     " LEFT JOIN extension_configuration c USING(source,package,version)"
     " WHERE b.source=? AND b.package=? AND b.version=? AND b.runtime_instance=?"
     " AND b.enabled=1 AND v.quarantined=0 AND json_extract(v.manifest,'$.contextStrategy')='extractive-v1'");
 if(!q)return 0;
 bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,instance);
 int valid=0;
 if(sqlite3_step(q)==SQLITE_ROW){
  const char *digest=(const char*)sqlite3_column_text(q,1);
  const char *configuration=(const char*)sqlite3_column_text(q,2);
  if(digest&&strlen(digest)==64&&configuration&&!extension_dependency_status(s,source,q,0)){
   snprintf(out->instance,sizeof out->instance,"%s",instance);
   memcpy(out->digest,digest,65);
   dc_sha256(configuration,strlen(configuration),out->configuration);
   valid=1;
  }
 }
 sqlite3_finalize(q);
 return valid;
}
#include "extension_resource_grants.inc"
typedef enum { COMMAND_DIRECT, TOOL_BOUND, TOOL_ATTACHMENTS } extension_command_mode;
static const char *invocation_category(J *result,const char *host,const char *method,int tool){
 const char *effect=str(result,"effectState");
 J *data=get(result,"data");
 if(eq(effect,"not_started")&&eq(str(result,"error"),"cancelled"))return "cancelled";
 if(!eq(host,"node-dsh"))return NULL;
 if(eq(effect,"reported_failure"))return ordinary_failure_category(str(data,"failureCategory"));
 if(!eq(effect,"reported")||!json_object_get_boolean(get(result,"ok")))return NULL;
 if(tool){
  const char *category=ordinary_failure_category(str(data,"nativeToolFailureCategory"));
  if(category&&json_object_is_type(get(data,"isError"),json_type_boolean)&&json_object_get_boolean(get(data,"isError")))return category;
 }
 J *http=NULL;
 if(eq(method,"http")||eq(method,"http.upload.commit"))http=data;
 else if(eq(method,"http.pending"))http=get(data,"response");
 J *status=get(http,"status");
 if(json_object_is_type(status,json_type_int)&&json_object_get_int64(status)==429)return "rate_limited";
 return NULL;
}
static const char *invocation_failure_reason(const char *effect,const char *category,int policy_stop){
 if(eq(effect,"unknown"))return "extension_effect_unknown";
 if(policy_stop)return "extension_policy_disabled";
 if(eq(category,"network_unavailable"))return "extension_network_unavailable";
 if(eq(category,"network_timeout"))return "extension_network_timeout";
 if(eq(category,"rate_limited"))return "extension_rate_limited";
 if(eq(category,"cancelled"))return "extension_cancelled";
 return "extension_command_failed";
}
static J *command_inner(dc_store *s,J *r,const dc_hooks *hooks,const dc_worker_resource_input *resources,size_t grant_count,int strategy_only,extension_command_mode mode){
 const char *source=str(r,"source"),*package=str(r,"package"),*method=str(r,"command");if(!id(source)||!id(package)||!id(method))return fail("invalid_extension_command");extension_state *e=state(s);char identity[65];package_identity(source,package,identity);J *active=get(e->active,identity);if(!active)return fail("extension_not_active");if(get(r,"instance")&&!eq(str(r,"instance"),str(active,"instance")))return fail("extension_instance_changed");if(get(r,"version")&&!eq(str(r,"version"),str(active,"version")))return fail("extension_version_changed");char host[32],version[257];snprintf(host,sizeof host,"%s",str(active,"host")?str(active,"host"):"");snprintf(version,sizeof version,"%s",str(active,"version")?str(active,"version"):"");dc_worker *worker=extension_worker(e,host,identity);if(!dc_worker_alive(worker)){bound_worker_fault(s,e,host,identity,"host_unavailable");return fail("extension_host_unavailable");}
 sqlite3_stmt *check=prep(s,"SELECT quarantined,manifest FROM extension_versions WHERE source=? AND package=? AND version=?");if(check){bind(check,1,source);bind(check,2,package);bind(check,3,version);}
 int checked=check?sqlite3_step(check):SQLITE_ERROR,blocked=checked!=SQLITE_ROW||sqlite3_column_int(check,0);
 const char *dependency_error=blocked?NULL:extension_dependency_status(s,source,check,1);
 int declared=grant_count&&!blocked&&extension_reads_resources(check);
 sqlite3_finalize(check);
 if(blocked)return fail("extension_quarantined");
 if(dependency_error)return fail(dependency_error);
 if(grant_count&&(!declared||(!eq(host,SANDBOX_HOST)&&(!eq(host,"python")||!e->python_resources))))return fail("extension_resource_channel_unavailable");
 if(eq(method,"http")){
  const char *url=str(get(r,"arguments"),"url");if(url&&!strncmp(url,"/sidebar/bundle/",16)){
   sqlite3_stmt *q=prep(s,"SELECT path,files FROM extension_versions WHERE source=? AND package=? AND version=?");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}int intact=0;if(q&&sqlite3_step(q)==SQLITE_ROW){const char *path=(const char*)sqlite3_column_text(q,0),*raw=(const char*)sqlite3_column_text(q,1);J *files=dunlin_json_parse(raw,strlen(raw));intact=dc_package_verify(path,files);json_object_put(files);}sqlite3_finalize(q);
   if(!intact){J *params=json_object_new_object();json_object_object_add(params,"id",json_object_new_string(identity));J *stopped=worker_request(s,worker,"plugins.deactivate",params,hooks);json_object_put(params);int cleaned=json_object_get_boolean(get(stopped,"ok"));json_object_put(stopped);if(!cleaned)bound_worker_fault(s,e,host,identity,"lazy_client_cleanup_failed");fault(s,source,package,version,"client","extension_client_integrity_failed");return fail("extension_client_integrity_failed");}
  }
 }
 const char *expected_configuration=str(r,"configurationHash");if(expected_configuration){sqlite3_stmt *config=prep(s,"SELECT coalesce((SELECT config FROM extension_configuration WHERE source=? AND package=? AND version=?),'{}')");if(config){bind(config,1,source);bind(config,2,package);bind(config,3,version);}char hash[65]="";if(config&&sqlite3_step(config)==SQLITE_ROW){const char *raw=(const char*)sqlite3_column_text(config,0);dc_sha256(raw,strlen(raw),hash);}sqlite3_finalize(config);if(strcmp(expected_configuration,hash))return fail("extension_configuration_changed");}
 if(eq(method,"http.pending")&&!pending_owned(s,r,active))return fail("extension_request_unavailable");
 J *context=NULL;const char *chat=str(r,"chat");
 if(chat&&!eq(method,"http.pending")&&!eq(method,"ui.close")&&!eq(method,"http.upload.release")){
  context=dc_chat_workspace_view(s,chat);if(!context||!json_object_get_boolean(get(context,"available"))){json_object_put(context);return fail("extension_chat_workspace_unavailable");}
  json_object_object_add(context,"chat",json_object_new_string(chat));
  sqlite3_stmt *cq=prep(s,"SELECT state FROM chats WHERE id=?");if(cq)bind(cq,1,chat);
  if(cq&&sqlite3_step(cq)==SQLITE_ROW){const char *raw=(const char*)sqlite3_column_text(cq,0);J *checkpoint=raw&&strlen(raw)<=8388608?dunlin_json_parse(raw,strlen(raw)):NULL;J *messages=get(checkpoint,"messages");int turns=0;
   if(json_object_is_type(messages,json_type_array))for(size_t i=0;i<json_object_array_length(messages);i++)if(eq(str(json_object_array_get_idx(messages,i),"role"),"user"))turns++;
   int rounds=json_object_get_int(get(checkpoint,"rounds"));if(turns>0&&rounds>0&&!json_object_get_boolean(get(checkpoint,"active"))){J *pos=json_object_new_object();json_object_object_add(pos,"turn",json_object_new_int(turns));json_object_object_add(pos,"step",json_object_new_int(rounds));json_object_object_add(context,"position",pos);}json_object_put(checkpoint);
  }sqlite3_finalize(cq);
 }

 J *arguments=get(r,"arguments");if(!json_object_is_type(arguments,json_type_object)){json_object_put(context);return fail("invalid_extension_arguments");}const char *raw=json_object_to_json_string_ext(arguments,JSON_C_TO_STRING_PLAIN);if(strlen(raw)>131072){json_object_put(context);return fail("extension_arguments_exceed_limit");}char digest[65],call[65],full[512];dc_sha256(raw,strlen(raw),digest);if(!strncmp(method,identity,64)&&method[64]==':')snprintf(full,sizeof full,"%s",method);else snprintf(full,sizeof full,"%s:%s",identity,method);
 sqlite3_stmt *q=prep(s,"SELECT lower(hex(randomblob(16)))");if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);json_object_put(context);return fail("storage_error");}snprintf(call,sizeof call,"%s",sqlite3_column_text(q,0));sqlite3_finalize(q);
 if(!record_invocation(s,call,source,package,version,method,digest,host)){json_object_put(context);return fail("invocation_audit_unavailable");}
 q=prep(s,"INSERT INTO extension_native_scopes(call,instance,chat,surface,operation) VALUES(?,?,?,?,?)");if(q){bind(q,1,call);bind(q,2,str(active,"instance"));bind(q,3,chat);bind(q,4,str(arguments,"_surface"));const char *url=str(arguments,"url");int interactive=eq(package,"dsh-better-sidebar")&&eq(method,"http")&&eq(str(arguments,"method"),"POST")&&(eq(url,"/sidebar/api/sidechat.prompt")||eq(url,"/sidebar/api/sidechat.start"));bind(q,5,eq(method,"ui.prompt")?"interactive-session":interactive?"interactive-agent":"none");}if(!step(q)){json_object_put(context);return fail("native_scope_audit_unavailable");}
 J *helper_plan=dc_helpers_plan(s,call,r);if(!json_object_get_boolean(get(helper_plan,"ok"))){json_object_put(context);q=prep(s,"UPDATE extension_calls SET status='reported_failure',finished=unixepoch() WHERE id=?");if(q)bind(q,1,call);step(q);return helper_plan;}json_object_put(helper_plan);
 J *params=json_object_new_object();json_object_object_add(params,"nativeCall",json_object_new_string(call));if(eq(package,"dshmarket")){J *rows=inventory(s);if(!json_object_get_boolean(get(rows,"ok"))){json_object_put(rows);json_object_put(params);json_object_put(context);return fail("storage_error");}json_object_object_add(params,"nativeInventory",json_object_get(get(rows,"data")));json_object_object_add(params,"nativeManagedInstall",market_install_policy());json_object_put(rows);}if(context)json_object_object_add(params,"nativeContext",context);json_object_object_add(params,"plugin",json_object_new_string(identity));json_object_object_add(params,"command",json_object_new_string(full));json_object_object_add(params,"arguments",json_object_get(arguments));json_object_object_add(params,"nativeQuestions",json_object_new_boolean(hooks&&hooks->approve));
 if(mode!=COMMAND_DIRECT&&eq(host,"node-dsh")&&!strncmp(full+65,"tool:",5)){
  json_object_object_add(params,"nativeToolApproval",json_object_new_boolean(1));
  json_object_object_add(params,"toolFaultReceipt",json_object_new_boolean(1));
  if(mode==TOOL_ATTACHMENTS){
   json_object_object_add(params,"attachmentTransport",json_object_new_string("dunlin.tool-attachments@1"));
   json_object_object_add(params,"correctiveContexts",json_object_new_boolean(1));
  }
 }
 J *result=NULL;
 const char *closing_surface=str(arguments,"_surface");
 if(eq(method,"ui.close")&&!pending_harvest(s,worker,active,closing_surface?closing_surface:"")){
  json_object_put(params);mark_invocation_unknown(s,call);
  return invocation_reply(0,"extension_pending_receipt_unavailable",NULL,"unknown");
 }
 if(grant_count){
  J *review=json_object_new_object();
  if(!review){json_object_put(params);return reject_extension_grants(s,call,"out_of_memory");}
  const char *keys[]={"source","package","version","instance","command","argumentsSha256","call"};
  const char *values[]={source,package,version,str(active,"instance"),method,digest,call};
  for(size_t i=0;i<sizeof keys/sizeof keys[0];i++)json_object_object_add(review,keys[i],json_object_new_string(values[i]));
  dc_worker_resource_input snapshots[DC_WORKER_RESOURCE_GRANTS_MAX]={0};
  const char *error=prepare_extension_grants(s,call,review,hooks,resources,snapshots,grant_count);
  json_object_put(review);
  if(!error){
   char *response=dc_worker_call_with_resources(worker,"plugins.command",
       json_object_to_json_string_ext(params,JSON_C_TO_STRING_PLAIN),hooks,NULL,NULL,
       identity,snapshots,grant_count);
   result=response?dunlin_json_parse(response,strlen(response)):NULL;
   dc_free(response);
  }
  free_extension_grants(snapshots,grant_count);
  if(error){json_object_put(params);return reject_extension_grants(s,call,error);}
 }else if(strategy_only){
  char *response=dc_worker_call(worker,"plugins.command",json_object_to_json_string_ext(params,JSON_C_TO_STRING_PLAIN),hooks);
  result=response?dunlin_json_parse(response,strlen(response)):NULL;
  dc_free(response);
 }else{
  result=eq(method,"http")?market_http_action(s,package,arguments,call,hooks):NULL;
  if(!result)result=worker_request(s,worker,"plugins.command",params,hooks);
 }
 json_object_put(params);
 for(unsigned count=0;result&&json_object_get_boolean(get(result,"ok"))&&get(get(result,"data"),"nativeQuestion");count++){
  J *data=get(result,"data"),*question=get(data,"nativeQuestion");const char *continuation=str(data,"continuation");
  if(count>=4||!continuation||strlen(continuation)>64||!json_object_is_type(question,json_type_object)||strlen(json_object_to_json_string_ext(question,JSON_C_TO_STRING_PLAIN))>32768){json_object_put(result);result=NULL;break;}
  J *review=json_object_new_object();json_object_object_add(review,"package",json_object_new_string(package));json_object_object_add(review,"version",json_object_new_string(version));json_object_object_add(review,"question",json_object_get(question));const char *raw=json_object_to_json_string_ext(review,JSON_C_TO_STRING_PLAIN);char question_hash[65];dc_sha256(raw,strlen(raw),question_hash);
  int allowed=hooks&&hooks->approve&&(!hooks->cancelled||!hooks->cancelled(hooks->user))&&hooks->approve(hooks->user,"extension.confirm",raw)>0;json_object_put(review);
  q=prep(s,"INSERT INTO extension_questions(call,id,question_hash,decision) VALUES(?,?,?,?)");if(q){bind(q,1,call);bind(q,2,continuation);bind(q,3,question_hash);bind(q,4,allowed?"allowed_once":"denied");}int audited=step(q);
  if(audited&&allowed&&eq(package,"dsh-checkpoint-rewind")&&eq(method,"slash:rewind")&&(eq(str(question,"question"),"Restore the plugin configuration to this checkpoint snapshot?")||eq(str(question,"question"),"Restore the workspace, session context, and/or configuration to this checkpoint?"))){q=prep(s,"UPDATE extension_native_scopes SET operation='interactive-config-restore' WHERE call=?");if(q)bind(q,1,call);audited=step(q)&&sqlite3_changes(s->db)==1;}if(!audited)allowed=0;
  params=json_object_new_object();json_object_object_add(params,"plugin",json_object_new_string(identity));json_object_object_add(params,"id",json_object_new_string(continuation));json_object_object_add(params,"allowed",json_object_new_boolean(allowed));json_object_put(result);result=worker_request(s,worker,"plugins.answer",params,hooks);json_object_put(params);if(!audited){json_object_put(result);result=NULL;break;}
 }
 /* The published handler may catch a native exception. A missing C receipt
  * remains authoritative, and cleanup is safe only after the FD3 frame unwinds. */
 if(!native_effects_settled(s,call)||!native_settings_settled(s,call)||dc_helpers_uncertain(s,source,package,str(active,"instance"))){
  json_object_put(result);return native_receipt_fault(s,e,worker,source,package,version,host,identity,call,"native_effect_receipt_unknown");
 }
 int retained=0;J *pending_data=get(result,"data");
 int model_tool=mode!=COMMAND_DIRECT&&eq(host,"node-dsh")&&!strncmp(full+65,"tool:",5);
 const char *category=invocation_category(result,host,method,model_tool);
 const char *pending_id=eq(method,"http.pending")?str(arguments,"id"):NULL;
 char pending_call[65]="";
 if(result&&json_object_get_boolean(get(result,"ok"))){
  if((eq(method,"http")||eq(method,"http.upload.commit"))&&get(pending_data,"pendingHandle")){retained=pending_begin(s,r,active,version,call,str(pending_data,"pendingHandle"));if(!retained){json_object_put(result);result=NULL;}}
  else if(pending_id&&json_object_get_boolean(get(pending_data,"ready"))){
   int cancelled=json_object_get_boolean(get(arguments,"release"))&&json_object_get_boolean(get(pending_data,"cancelled"));
   if(!pending_receipt(s,pending_id,get(pending_data,"response"))||
      !pending_finish(s,pending_id,cancelled?"cancelled_effects_possible":"reported",cancelled?"cancelled":category,pending_call)){
    json_object_put(result);result=NULL;
   }
  }
  else if(eq(method,"ui.close")){char owner[161];snprintf(owner,sizeof owner,"%s:%s",identity,str(active,"instance"));dl_terminal_release_surface(e->terminals,owner,closing_surface);if(!pending_close(s,source,package,str(active,"instance"),closing_surface?closing_surface:"",eq(host,"node-dsh")?"unknown":"cancelled_effects_possible")){json_object_put(result);result=NULL;}}
 }else if(pending_id&&eq(str(result,"effectState"),"reported_failure")&&!pending_finish(s,pending_id,"reported_failure",category,pending_call)){json_object_put(result);result=NULL;}
 if(result&&json_object_get_boolean(get(result,"ok"))&&(eq(method,"http")||eq(method,"ui.prompt"))&&!get(get(result,"data"),"pendingHandle")&&!native_jobs_receipt(s,call,get(result,"data"))){json_object_put(result);result=NULL;}
 const char *effect=result?str(result,"effectState"):"unknown";if(!effect)effect="unknown";
 if(eq(effect,"unknown"))category=NULL;
 q=prep(s,retained?"UPDATE extension_calls SET status='running' WHERE id=?2":
                   "UPDATE extension_calls SET status=?1,finished=unixepoch(),failure_category=?3 WHERE id=?2");
 if(q){bind(q,1,effect);bind(q,2,call);if(!retained){if(category)bind(q,3,category);else sqlite3_bind_null(q,3);}}
 if(!step(q)||sqlite3_changes(s->db)!=1){
  json_object_put(result);mark_invocation_unknown(s,call);
  bound_worker_fault_for_call(s,e,host,identity,"invocation_finalization_failed",call);
  return invocation_reply(0,"invocation_finalization_failed",NULL,"unknown");
 }
 if(retained&&!dc_helpers_handoff(s,call)){json_object_put(result);return native_receipt_fault(s,e,worker,source,package,version,host,identity,call,"helper_handoff_receipt_unknown");}
 int success=result&&json_object_get_boolean(get(result,"ok"));
 int policy_stop=category&&(!pending_id||*pending_call)&&apply_fault_classification(s,category);
 J *data=get(result,"data"),*fault_result=NULL;
 if(success&&model_tool){
  J *candidate=get(data,"nativeToolFaultResult");
  J *failed=get(candidate,"isError");
  if(json_object_is_type(failed,json_type_boolean)&&json_object_get_boolean(failed))fault_result=candidate;
 }
 if(!success&&eq(effect,"unknown"))bound_worker_fault_for_call(s,e,host,identity,"host_disconnected_or_protocol_error",call);
 else if(fault_result||policy_stop||(!success&&!category&&json_object_get_int(get(data,"code"))==-32603)){
  pending_harvest(s,worker,active,NULL);
  pending_close(s,source,package,str(active,"instance"),NULL,"unknown");
  sqlite3_int64 fault_id=fault_with_context(s,source,package,version,"command",policy_stop?"extension_policy_disabled":"plugin_unhandled_error",host,*pending_call?pending_call:call);
  if(fault_result){
   fault_diagnostic_text(s,fault_id,str(data,"nativeToolFaultDiagnostic"));
   J *settled=json_object_get(fault_result);
   if(json_object_object_add(result,"data",settled)){
    json_object_put(settled);
    json_object_object_del(result,"data");
    success=0;
   }
  }else if(!policy_stop)fault_diagnostic(s,fault_id,result);
  J *params=json_object_new_object();
  json_object_object_add(params,"id",json_object_new_string(identity));
  J *stopped=worker_request(s,worker,"plugins.deactivate",params,NULL);
  int confirmed=plugin_stop_confirmed(stopped);
  json_object_put(stopped);json_object_put(params);
  if(!confirmed)bound_worker_fault(s,e,host,identity,"plugin_stop_unconfirmed");
  else if(eq(host,SANDBOX_HOST))sandbox_slot_close(sandbox_lookup(e,identity));
  record_fault_stop(s,fault_id,confirmed?"deactivated":"host_closed");
 }
 if(success&&eq(package,"dsh-project-manager")&&eq(method,"http")){
  const char *url=str(arguments,"url");J *body=get(arguments,"body"),*response=get(result,"data"),*response_body=get(response,"body");const char *cid=str(body,"sessionId"),*title=str(response_body,"title");
  if((eq(url,"/_dsh/dsh-project-manager/api/session/bind")||eq(url,"/_dsh/dsh-project-manager/session/bind"))&&id(cid)&&title&&json_object_get_boolean(get(response_body,"ok"))&&!dc_rename_chat(s,cid,title)){json_object_put(result);return fail("native_session_title_sync_failed");}
 }
 return invocation_reply(success,success?NULL:invocation_failure_reason(effect,category,policy_stop),result,effect);
}
static J *command(dc_store *s,J *r,const dc_hooks *hooks){return command_inner(s,r,hooks,NULL,0,0,COMMAND_DIRECT);}
J *dc_extensions_tool_invoke(dc_store *s,J *r,const dc_hooks *hooks,int attachments){
 void *scope=dc_extensions_scope_enter(s);if(!scope)return fail("extension_state_unavailable");
 extension_command_mode mode=attachments?TOOL_ATTACHMENTS:TOOL_BOUND;
 J *result=command_inner(s,r,hooks,NULL,0,0,mode);
 dc_extensions_scope_leave(scope);return result;
}
J *dc_extension_strategy_request(dc_store *s,J *r,const dc_hooks *hooks){
 if(!eq(str(r,"command"),"compress_context")||!str(r,"instance")||!str(r,"configurationHash"))
  return fail("invalid_extension_strategy_request");
 return command_inner(s,r,hooks,NULL,0,1,COMMAND_DIRECT);
}
static void enforce_unlocked(dc_store *s,const dc_hooks *hooks){
 extension_state *e=state(s);
 if(!e)return;
 J *checklist=json_object_new_array();
 json_object_object_foreach(e->active,key,value){
  J *item=json_object_new_object();
  json_object_object_add(item,"id",json_object_new_string(key));
  json_object_object_add(item,"record",json_object_get(value));
  json_object_array_add(checklist,item);
 }
 for(size_t i=0;i<json_object_array_length(checklist);i++){
  J *item=json_object_array_get_idx(checklist,i),*record=get(item,"record");
  const char *source=str(record,"source"),*package=str(record,"package"),*version=str(record,"version");
  sqlite3_stmt *q=prep(s,"SELECT quarantined,manifest FROM extension_versions WHERE source=? AND package=? AND version=?");
  if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
  int row=q?sqlite3_step(q):SQLITE_ERROR;
  int quarantined=row!=SQLITE_ROW||sqlite3_column_int(q,0);
  const char *dependency=quarantined?NULL:extension_dependency_status(s,source,q,1);
  sqlite3_finalize(q);
  if(!quarantined&&!dependency)continue;
  const char *host=str(record,"host"),*identity=str(item,"id");
  dc_worker *worker=extension_worker(e,host,identity);
  if(dependency){
   /* Dependency loss is a regular, audited disable and never an enable retry.
    * If this caller holds a transaction, invocation admission still refuses. */
   if(!sqlite3_get_autocommit(s->db))continue;
   J *disable=json_object_new_object();
   json_object_object_add(disable,"op",json_object_new_string("extensions.bind"));
   json_object_object_add(disable,"source",json_object_new_string(source));
   json_object_object_add(disable,"package",json_object_new_string(package));
   json_object_object_add(disable,"version",json_object_new_string(version));
   json_object_object_add(disable,"enabled",json_object_new_boolean(0));
   J *result=activate(s,disable,hooks);
   json_object_put(disable);
   int stopped=json_object_get_boolean(get(result,"ok"));
   json_object_put(result);
   if(!stopped&&worker)bound_worker_fault(s,e,host,identity,"dependency_dispose_failed");
  }else if(worker){
   J *request=json_object_new_object();
   json_object_object_add(request,"id",json_object_get(get(item,"id")));
   J *result=worker_request(s,worker,"plugins.deactivate",request,hooks);
   json_object_put(request);
   if(!result||!json_object_get_boolean(get(result,"ok")))bound_worker_fault(s,e,host,identity,"quarantine_dispose_failed");
   else if(eq(host,SANDBOX_HOST))sandbox_slot_close(sandbox_lookup(e,identity));
   json_object_put(result);
  }
  json_object_object_del(e->active,str(item,"id"));
 }
 json_object_put(checklist);
}
static int color(const char *p){return p&&strlen(p)==7&&p[0]=='#'&&strspn(p+1,"0123456789abcdefABCDEF")==6;}
static int color_value(J *v){return json_object_is_type(v,json_type_string)&&json_object_get_string_len(v)==7&&color(json_object_get_string(v));}
static J *theme_tokens(J *values){
 J *tokens=json_object_new_object();const char *keys[]={"background","surface","text","secondary"};
 for(size_t k=0;k<4;k++){J *v=get(values,keys[k]);if(color_value(v))json_object_object_add(tokens,keys[k],json_object_get(v));}
 return tokens;
}
static J *web_theme_tokens(J *values){
 if(!json_object_is_type(values,json_type_object)||json_object_object_length(values)>256)return NULL;J *out=json_object_new_object();
 json_object_object_foreach(values,key,value){const char *text=json_object_is_type(value,json_type_string)?json_object_get_string(value):NULL;size_t n=text?strlen(text):0;
  if((strncmp(key,"--dsw-",6)&&strncmp(key,"--shiki-",8))||strlen(key)>118||strspn(key,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-")!=strlen(key)||!text||!n||n>256||n!=(size_t)json_object_get_string_len(value)||strspn(text,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789#(),.% -")!=n||strstr(text,"url")||(!color(text)&&strncmp(text,"rgba(",5)&&strncmp(text,"color-mix(in srgb, ",19))){json_object_put(out);return NULL;}
  json_object_object_add(out,key,json_object_get(value));
 }return out;
}
static J *themes(dc_store *s,const dc_hooks *hooks){
 J *a=json_object_new_array();sqlite3_stmt *q=prep(s,"SELECT v.source,v.package,v.version,v.digest,v.manifest FROM extension_versions v WHERE v.quarantined=0 AND NOT " FAULT_VERSION_BLOCKED("v") " ORDER BY v.rowid DESC");if(!q){json_object_put(a);return fail("storage_error");}int rc;
 while((rc=sqlite3_step(q))==SQLITE_ROW){const char *raw=(const char*)sqlite3_column_text(q,4);J *m=dunlin_json_parse(raw,strlen(raw)),*theme=get(m,"theme");if(eq(str(m,"kind"),"theme")&&eq(str(get(m,"engines"),"host"),"native-theme")&&!dc_catalog_dependencies_error(s,(const char*)sqlite3_column_text(q,0),m)&&color_value(get(get(theme,"tokens"),"accent"))&&(eq(str(theme,"scheme"),"light")||eq(str(theme,"scheme"),"dark"))){J *o=json_object_new_object();char identity[65],key[200];package_identity((const char*)sqlite3_column_text(q,0),(const char*)sqlite3_column_text(q,1),identity);snprintf(key,sizeof key,"extension:%s:%s",sqlite3_column_text(q,3),identity);json_object_object_add(o,"id",json_object_new_string(key));json_object_object_add(o,"name",json_object_new_string(str(m,"displayName")?str(m,"displayName"):str(m,"packageId")));json_object_object_add(o,"scheme",json_object_get(get(theme,"scheme")));json_object_object_add(o,"accent",json_object_get(get(get(theme,"tokens"),"accent")));json_object_object_add(o,"tokens",theme_tokens(get(theme,"tokens")));json_object_array_add(a,o);}json_object_put(m);}
 sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return fail("storage_error");}extension_state *e=state(s);dc_worker *hosts[2+EXTENSION_SANDBOX_LIMIT];size_t count=extension_workers(e,hosts);for(size_t h=0;h<count;h++){if(!dc_worker_alive(hosts[h]))continue;J *p=json_object_new_object(),*r=worker_request(s,hosts[h],"plugins.contributions",p,hooks);json_object_put(p);J *data=get(r,"data");for(size_t i=0;json_object_is_type(data,json_type_array)&&i<json_object_array_length(data);i++){J *v=json_object_array_get_idx(data,i);if(!active_worker_contribution(e,hosts[h],v)||!eq(str(v,"kind"),"theme")||!color_value(get(get(v,"tokens"),"accent"))||(!eq(str(v,"scheme"),"light")&&!eq(str(v,"scheme"),"dark")))continue;J *o=json_object_new_object();char key[512];snprintf(key,sizeof key,"plugin:%s",str(v,"id"));json_object_object_add(o,"id",json_object_new_string(key));json_object_object_add(o,"name",json_object_new_string(str(v,"title")?str(v,"title"):str(v,"name")?str(v,"name"):"扩展主题"));json_object_object_add(o,"preference",json_object_new_string(str(v,"name")?str(v,"name"):""));json_object_object_add(o,"scheme",json_object_get(get(v,"scheme")));json_object_object_add(o,"accent",json_object_get(get(get(v,"tokens"),"accent")));json_object_object_add(o,"tokens",theme_tokens(get(v,"tokens")));J *web=web_theme_tokens(get(v,"webTokens"));if(web)json_object_object_add(o,"webTokens",web);json_object_array_add(a,o);}json_object_put(r);}return reply(1,NULL,a);
}
#if defined(__APPLE__)
static int trusted_review_current(dc_store *s,const char *source,const char *package,
 const char *version,const recovery_review *review){
 extension_state *e=state(s);
 if(!review||!trusted_python_registered(s,e)||!eq(e->python_runtime_digest,review->engine_digest))return 0;
 sqlite3_stmt *q=prep(s,"SELECT v.manifest FROM extension_versions v WHERE v.source=?1 AND v.package=?2"
  " AND v.version=?3 AND v.digest=?4 AND v.error<>'catalog_withdrawal' AND NOT EXISTS"
  " (SELECT 1 FROM extension_calls c WHERE c.source=?1 AND c.package=?2 AND c.status='unknown')");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,review->package_digest);}
 int row=q?sqlite3_step(q):SQLITE_ERROR;
 J *manifest=row==SQLITE_ROW?dunlin_json_parse((const char*)sqlite3_column_text(q,0),
   (size_t)sqlite3_column_bytes(q,0)):NULL;
 sqlite3_finalize(q);
 int ok=json_object_is_type(manifest,json_type_object)&&
    !extension_manifest_gate(s,manifest)&&!dc_catalog_dependencies_error(s,source,manifest);
 json_object_put(manifest);
 const char *error=NULL;
 J *config=ok?extension_saved_configuration(s,source,package,version,&error):NULL;
 if(config){
  extension_normalize_configuration(package,config);
  char digest[65];
  dl_switch_config_hash(json_object_to_json_string_ext(config,JSON_C_TO_STRING_PLAIN),digest);
  ok=eq(digest,review->configuration_digest);
  json_object_put(config);
  return ok;
 }
 return 0;
}
#endif

static J *finish_fault_recovery(dc_store *s,const char *source,const char *package,
 const char *version,const dc_hooks *hooks,const recovery_review *review,int trusted_review){
 if(compat_cancelled(hooks))return fail("cancelled");
 if(!sql(s,"BEGIN IMMEDIATE"))return fail("storage_error");
#if defined(__APPLE__)
 if(trusted_review&&!trusted_review_current(s,source,package,version,review)){
  sql(s,"ROLLBACK");
  return fail("extension_recovery_review_changed");
 }
#else
 (void)trusted_review;
#endif
 sqlite3_stmt *q=prep(s,"UPDATE extension_bindings SET enabled=0,runtime_instance='' "
    "WHERE source=?1 AND package=?2 AND version=?3 AND enabled=1");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
 int ok=step(q);
 if(ok){
  q=prep(s,"SELECT 1 FROM extension_bindings WHERE source=?1 AND package=?2 AND version=?3 AND enabled=1");
  if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
  ok=q&&sqlite3_step(q)==SQLITE_DONE;
  sqlite3_finalize(q);
 }
 if(ok){
  q=prep(s,"UPDATE extension_versions SET quarantined=0,error='' "
      "WHERE source=?1 AND package=?2 AND version=?3 AND error<>'catalog_withdrawal'");
  if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
  ok=step(q)&&sqlite3_changes(s->db)==1;
 }
 if(ok){
  q=prep(s,"DELETE FROM extension_fault_holds WHERE source=?1 AND package=?2 AND version=?3");
  if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
  ok=step(q);
 }
 if(ok){
  q=prep(s,"UPDATE extension_faults SET isolation_resolved=1 WHERE source=?1 AND package=?2 AND version=?3 AND " FAULT_UNRESOLVED);
  if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}
  ok=step(q)&&fault_version_held(s,source,package,version)==0;
 }
#if defined(__APPLE__)
 if(ok&&review)ok=recovery_review_save(s,source,package,version,review);
#endif
 int cancelled=compat_cancelled(hooks);
 if(ok&&!cancelled&&sql(s,"COMMIT")){
  J *result=inventory(s);
  if(review&&json_object_get_boolean(get(result,"ok")))
   json_object_object_add(result,"isolatedRecoveryTrial",json_object_new_boolean(1));
  return result;
 }
 sql(s,"ROLLBACK");
 return fail(cancelled?"cancelled":"storage_error");
}
static J *recover(dc_store *s,J *r,const dc_hooks *hooks){
 const char *source=str(r,"source"),*package=str(r,"package"),*version=str(r,"version");if(!id(source)||!id(package)||!id(version))return fail("invalid_extension_reference");sqlite3_stmt *q=prep(s,"SELECT 1 FROM extension_calls WHERE source=? AND package=? AND status='unknown' LIMIT 1");if(q){bind(q,1,source);bind(q,2,package);}int pending=q?sqlite3_step(q):SQLITE_ERROR;sqlite3_finalize(q);if(pending==SQLITE_ROW)return fail("unresolved_extension_effect_unknown");if(pending!=SQLITE_DONE)return fail("storage_error");
 q=prep(s,"SELECT path,files,manifest,error,quarantined,digest FROM extension_versions WHERE source=? AND package=? AND version=?");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);return fail("extension_version_missing");}if(eq((const char*)sqlite3_column_text(q,3),"catalog_withdrawal")){sqlite3_finalize(q);return fail("version_withdrawn");}char *path=strdup((const char*)sqlite3_column_text(q,0));const char *raw=(const char*)sqlite3_column_text(q,1);J *files=dunlin_json_parse(raw,strlen(raw));raw=(const char*)sqlite3_column_text(q,2);J *manifest=dunlin_json_parse(raw,strlen(raw));
 int held=fault_version_held(s,source,package,version);
 int sandbox_recovery=0,node_recovery=0,trusted_recovery=0;
 const recovery_review *completed_review=NULL;
#if defined(__APPLE__)
 int isolated=sqlite3_column_int(q,4)||held==1;
 int python_sandbox=sandbox_requested(manifest);
 int trusted_python=eq(str(get(manifest,"engines"),"host"),"python")&&!python_sandbox;
 int node_host=eq(str(get(manifest,"engines"),"host"),"node-dsh");
 int review_exists=(python_sandbox||node_host||trusted_python)?recovery_review_exists(s,source,package,version):0;
 sandbox_recovery=python_sandbox&&(isolated||review_exists==1);
 node_recovery=node_host&&(isolated||review_exists==1);
 trusted_recovery=trusted_python&&(isolated||review_exists==1);
 char package_digest[65];
 snprintf(package_digest,sizeof package_digest,"%s",sqlite3_column_text(q,5));
 recovery_review review;
#endif
 sqlite3_finalize(q);
 const char *gate=held<0?"storage_error":dc_package_verify(path,files)?extension_manifest_gate(s,manifest):"extension_integrity_failed";
 if(!gate)gate=dc_catalog_dependencies_error(s,source,manifest);
#if defined(__APPLE__)
 if(!gate&&review_exists<0)gate="storage_error";
 if(!gate&&(sandbox_recovery||node_recovery||trusted_recovery)){
  char identity[65];
  package_identity(source,package,identity);
  extension_state *e=state(s);
  const char *active_version=e?str(get(e->active,identity),"version"):NULL;
  /* A recovery check must not touch an active instance. A different version
   * can remain active while this quarantined version is checked. */
  if(!e)
   gate="out_of_memory";
  else if(!sqlite3_get_autocommit(s->db)||eq(active_version,version))
   gate="extension_transaction_busy";
  else if(compat_cancelled(hooks))
   gate="cancelled";
  else{
   gate=client_data_read(s,source,package,package_digest,manifest,NULL);
   J *config=gate?NULL:extension_saved_configuration(s,source,package,version,&gate);
   if(config){
    extension_normalize_configuration(package,config);
    if(trusted_recovery){
     // 已停用的隔离试跑不能改由宿主直接加载扩展。
     gate="trusted_python_recovery_environment_unavailable";
    }else gate=isolated_recovery_trial(s,e,source,package,package_digest,path,files,manifest,config,sandbox_recovery,&review,hooks);
    if(!gate)completed_review=&review;
    json_object_put(config);
   }
  }
 }
#endif
 free(path);
 json_object_put(files);
 json_object_put(manifest);
 if(gate)return fail(gate);
 if(sandbox_recovery||node_recovery||trusted_recovery||held)
  return finish_fault_recovery(s,source,package,version,hooks,completed_review,trusted_recovery);
 q=prep(s,"UPDATE extension_versions SET quarantined=0,error='' WHERE source=? AND package=? AND version=?");if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);}return step(q)?inventory(s):fail("storage_error");
}
/* Startup is explicit and reuses only previously approved executable paths.
 * No download/upgrade and no retry of quarantined or unknown-effect packages. */
static void stop_host_python(extension_state *e)
{
 dc_worker_close(e->python_worker);
 e->python_worker=NULL;
 e->python_resources=0;
 e->python_runtime_digest[0]=0;
 clear_host(e,"python");
 free(e->python);
 e->python=NULL;
#if !defined(__APPLE__)
 sandbox_close_all(e);
 clear_host(e,SANDBOX_HOST);
#endif
}

static int managed_python_hello(J *hello,const char *digest){
 J *runtime=get(hello,"runtime"),*methods=get(hello,"methods");
 if(!eq(str(runtime,"permissionModel"),"trusted-full-host")||
    !eq(str(runtime,"managedRuntimeDigest"),digest)||
    !json_object_is_type(methods,json_type_array))return 0;
 const char *required[]={"plugins.activate","plugins.deactivate","plugins.list"};
 for(size_t i=0;i<sizeof required/sizeof *required;i++){
  int found=0;
  for(size_t j=0;j<json_object_array_length(methods);j++){
   J *method=json_object_array_get_idx(methods,j);
   if(json_object_is_type(method,json_type_string)&&
      (size_t)json_object_get_string_len(method)==strlen(required[i])&&
      eq(json_object_get_string(method),required[i]))found=1;
  }
  if(!found)return 0;
 }
 return 1;
}

static dc_worker *open_python_worker(dc_store *s,extension_state *e,const char *executable,
 const char *digest,int native_bridge,const dc_hooks *hooks,char **failure){
 int managed=digest!=NULL;
 char home[PATH_MAX],script[PATH_MAX];
 if(snprintf(home,sizeof home,"%s/Python",s->directory)>=(int)sizeof home||
    snprintf(script,sizeof script,"%s/hosts/python/worker.py",e->assets)>=(int)sizeof script)
  {*failure=strdup("python_configuration_invalid");return NULL;}
 if(mkdir(home,0700)){
  struct stat st;
  if(lstat(home,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077))
   {*failure=strdup("python_home_invalid");return NULL;}
 }
 J *config=json_object_new_object(),*args=json_object_new_array();
 if(!config||!args){
  json_object_put(config);json_object_put(args);
  *failure=strdup("out_of_memory");return NULL;
 }
 json_object_object_add(config,"executable",json_object_new_string(executable));
 json_object_object_add(config,"home",json_object_new_string(home));
 json_object_object_add(config,"nativeBridge",json_object_new_boolean(native_bridge));
 if(managed){
  const char *flags[]={"-I","-S","-u","-X","utf8"};
  for(size_t i=0;i<sizeof flags/sizeof *flags;i++)
   json_object_array_add(args,json_object_new_string(flags[i]));
 }
 json_object_array_add(args,json_object_new_string("-B"));
 json_object_array_add(args,json_object_new_string(script));
 if(managed){
  json_object_array_add(args,json_object_new_string("--managed"));
  json_object_array_add(args,json_object_new_string(digest));
 }
 json_object_object_add(config,"args",args);
 dc_worker *next=dc_worker_open(json_object_to_json_string_ext(config,JSON_C_TO_STRING_PLAIN),hooks,failure);
 json_object_put(config);
 return next;
}

#if defined(__APPLE__)
static int trusted_python_registered(dc_store *s,extension_state *e){
 if(!e||!e->assets||!dc_worker_alive(e->python_worker)||
    !eq(e->python,DC_MANAGED_PYTHON_EXECUTABLE)||!client_data_digest(e->python_runtime_digest))return 0;
 sqlite3_stmt *q=prep(s,"SELECT executable,managed_runtime_digest FROM extension_python"
  " WHERE singleton=1 AND desired=1");
 const char *executable=NULL,*digest=NULL;
 int valid=q&&sqlite3_step(q)==SQLITE_ROW&&client_data_text(q,0,&executable)&&
   client_data_text(q,1,&digest)&&eq(executable,e->python)&&eq(digest,e->python_runtime_digest);
 sqlite3_finalize(q);
 return valid;
}

static const char *probe_trusted_python(dc_store *s,extension_state *e,char version[33],const dc_hooks *hooks){
 if(compat_cancelled(hooks))return "cancelled";
 if(!trusted_python_registered(s,e))return "trusted_python_recovery_environment_unavailable";
 char *failure=NULL;
 dc_worker *probe=open_python_worker(s,e,e->python,e->python_runtime_digest,0,hooks,&failure);
 free(failure);
 char *raw=probe?dc_worker_capabilities(probe):NULL;
 J *hello=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
 free(raw);
 const char *observed=str(get(hello,"runtime"),"version");
 int valid=observed&&*observed&&strlen(observed)<33&&
    eq(str(get(hello,"runtime"),"kind"),"python")&&managed_python_hello(hello,e->python_runtime_digest);
 if(valid)memcpy(version,observed,strlen(observed)+1);
 json_object_put(hello);
 dc_worker_close(probe);
 if(compat_cancelled(hooks))return "cancelled";
 return valid?NULL:"trusted_python_recovery_environment_unavailable";
}
#endif

static J *configure_python(dc_store *s,extension_state *e,J *r,const dc_hooks *hooks){
 const char *executable=str(r,"executable"),*digest=str(r,"managedRuntimeDigest");
 J *declared=NULL;
 int managed=json_object_object_get_ex(r,"managedRuntimeDigest",&declared);
 if(!e->assets||!executable||*executable!='/')return fail("python_configuration_invalid");
 if(managed){
#if defined(__APPLE__)
  if(!client_data_digest(digest)||!eq(executable,DC_MANAGED_PYTHON_EXECUTABLE))
   return fail("python_managed_runtime_invalid");
#else
  return fail("python_managed_runtime_invalid");
#endif
 }
 char *selected=strdup(executable),*failure=NULL;
 if(!selected)return fail("out_of_memory");
 dc_worker *next=open_python_worker(s,e,executable,managed?digest:NULL,1,hooks,&failure);
 if(!next){
  J *out=fail(compat_cancelled(hooks)?"cancelled":
    managed?"python_managed_runtime_unavailable":failure?failure:"python_start_failed");
  free(failure);free(selected);
  return out;
 }
 free(failure);
 char *cap=dc_worker_capabilities(next);
 J *hello=cap?dunlin_json_parse(cap,strlen(cap)):NULL;
 free(cap);
 J *runtime=get(hello,"runtime"),*channel=get(runtime,"resourceChannel");
 const char *version=str(runtime,"version"),*error=NULL;
 int major=0,minor=0;
 if(version)sscanf(version,"%d.%d",&major,&minor);
 int resource_enabled=json_object_is_type(channel,json_type_int)&&json_object_get_int64(channel)==1;
 if(!eq(str(runtime,"kind"),"python")||major!=3||minor<8)error="python_version_unsupported";
 else if(managed&&!managed_python_hello(hello,digest))error="python_managed_runtime_unavailable";
 else if(compat_cancelled(hooks))error="cancelled";
 json_object_put(hello);
 if(!error){
  sqlite3_stmt *saved=prep(s,"INSERT INTO extension_python(singleton,executable,desired,managed_runtime_digest)"
   " VALUES(1,?,1,?) ON CONFLICT(singleton) DO UPDATE SET executable=excluded.executable,"
   " desired=1,managed_runtime_digest=excluded.managed_runtime_digest");
  if(saved){
   bind(saved,1,executable);
   if(managed)bind(saved,2,digest);
   else sqlite3_bind_null(saved,2);
  }
  if(!step(saved))error="storage_error";
 }
 if(error){dc_worker_close(next);free(selected);return fail(error);}
 stop_host_python(e);
 e->python_worker=next;
 e->python_resources=resource_enabled;
 e->python=selected;
 if(managed)memcpy(e->python_runtime_digest,digest,sizeof e->python_runtime_digest);
 return reply(1,NULL,json_object_new_object());
}

static J *restore(dc_store *s,extension_state *e,J *request,const dc_hooks *hooks){
 J *host=NULL;
 int node_only=json_object_object_get_ex(request,"host",&host);
 if(node_only&&(!json_object_is_type(host,json_type_string)||!eq(json_object_get_string(host),"node-dsh")))
  return fail("invalid_restore_host");
 if(!e->assets)return fail("compatibility_assets_missing");
 int restored=0,failed=0;J *errors=json_object_new_array();
 const char *queries[]={"SELECT node FROM compatibility_environment WHERE desired=1",
                        "SELECT executable,managed_runtime_digest FROM extension_python WHERE desired=1"};
 for(int i=0;i<(node_only?1:2);i++){
  if(dc_worker_alive(i?e->python_worker:e->dsh))continue;
  sqlite3_stmt *q=prep(s,queries[i]);int rc=q?sqlite3_step(q):SQLITE_ERROR;
  const char *saved_path=NULL,*saved_digest=NULL;
  int valid=rc==SQLITE_ROW&&client_data_text(q,0,&saved_path)&&saved_path&&
      (!i||(client_data_text(q,1,&saved_digest)&&(!saved_digest||client_data_digest(saved_digest))));
  char *path=valid?strdup(saved_path):NULL,*digest=valid&&saved_digest?strdup(saved_digest):NULL;
  int digest_copied=!saved_digest||digest;
  sqlite3_finalize(q);
  if(rc==SQLITE_DONE)continue;
  if(!valid||!digest_copied||!path||!*path||access(path,X_OK)){failed++;json_object_array_add(errors,json_object_new_string(i?"python_saved_engine_unavailable":"dsh_saved_engine_unavailable"));free(path);free(digest);continue;}
  J *request=json_object_new_object();json_object_object_add(request,"op",json_object_new_string(i?"python.configure":"compat.enable"));json_object_object_add(request,i?"executable":"node",json_object_new_string(path));free(path);
  if(digest){json_object_object_add(request,"managedRuntimeDigest",json_object_new_string(digest));free(digest);}
  J *result=dc_extensions_request(s,request,hooks);json_object_put(request);
  if(!result||!json_object_get_boolean(get(result,"ok"))){failed++;json_object_array_add(errors,json_object_new_string(str(result,"error")?str(result,"error"):"environment_restore_failed"));}json_object_put(result);
 }
 sqlite3_stmt *q=prep(s,"SELECT b.source,b.package,b.version,COALESCE(c.config,'{}')"
  " FROM extension_bindings b JOIN extension_versions v ON v.source=b.source AND v.package=b.package AND v.version=b.version"
  " LEFT JOIN extension_configuration c ON c.source=b.source AND c.package=b.package AND c.version=b.version"
  " WHERE b.enabled=1 AND v.quarantined=0"
  " AND NOT " FAULT_VERSION_BLOCKED("v")
  " AND (?1=0 OR json_extract(v.manifest,'$.engines.host')='node-dsh')"
  " AND (json_extract(v.manifest,'$.engines.host')='native-theme'"
  " OR (json_extract(v.manifest,'$.engines.host')='node-dsh' AND EXISTS(SELECT 1 FROM compatibility_environment WHERE desired=1))"
  " OR (json_extract(v.manifest,'$.engines.host')='python' AND (EXISTS(SELECT 1 FROM extension_python WHERE desired=1)"
#if defined(__APPLE__)
  " OR json_extract(v.manifest,'$.permissionModel')='sandboxed'"
#endif
  " ))) ORDER BY b.source,b.package");
 if(q&&sqlite3_bind_int(q,1,node_only)!=SQLITE_OK){sqlite3_finalize(q);q=NULL;}
 J *pending=json_object_new_array();int rc=SQLITE_ERROR;
 while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
  J *item=json_object_new_object();const char *keys[]={"source","package","version"};for(int i=0;i<3;i++)json_object_object_add(item,keys[i],json_object_new_string((const char*)sqlite3_column_text(q,i)));
  const char *raw=(const char*)sqlite3_column_text(q,3);J *config=dunlin_json_parse(raw,strlen(raw));json_object_object_add(item,"config",config);json_object_object_add(item,"enabled",json_object_new_boolean(1));json_object_object_add(item,"acceptHostPermissions",json_object_new_boolean(1));json_object_array_add(pending,item);
 }
 sqlite3_finalize(q);
 if(rc!=SQLITE_DONE){json_object_put(pending);json_object_put(errors);return fail("storage_error");}
 for(size_t i=0;i<json_object_array_length(pending);i++){
  if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)){failed++;json_object_array_add(errors,json_object_new_string("restore_cancelled"));break;}
  J *item=json_object_array_get_idx(pending,i);char identity[65];package_identity(str(item,"source"),str(item,"package"),identity);
  if(eq(str(get(e->active,identity),"version"),str(item,"version")))continue;
  if(!json_object_is_type(get(item,"config"),json_type_object)){failed++;json_object_array_add(errors,json_object_new_string("saved_configuration_invalid"));continue;}
  J *result=activate(s,item,hooks);if(result&&json_object_get_boolean(get(result,"ok")))restored++;else{failed++;json_object_array_add(errors,json_object_new_string(str(result,"error")?str(result,"error"):"extension_restore_failed"));}json_object_put(result);
 }
 json_object_put(pending);J *report=json_object_new_object();json_object_object_add(report,"restored",json_object_new_int(restored));json_object_object_add(report,"failed",json_object_new_int(failed));json_object_object_add(report,"errors",errors);return reply(1,NULL,report);
}
#include "extension_client_patches.inc"
static J *clients(dc_store *s,const dc_hooks *hooks){
 dc_extensions_enforce(s,hooks);extension_state *e=state(s);J *a=json_object_new_array();
 if(!e||!dc_worker_alive(e->dsh))return reply(1,NULL,a);
 sqlite3_stmt *q=prep(s,"SELECT b.source,b.package,b.version,v.manifest,v.path,v.files,v.digest,COALESCE(c.config,'{}') FROM extension_bindings b JOIN extension_versions v ON v.source=b.source AND v.package=b.package AND v.version=b.version LEFT JOIN extension_configuration c ON c.source=b.source AND c.package=b.package AND c.version=b.version WHERE b.enabled=1 AND v.quarantined=0 ORDER BY b.package,b.source");
 if(!q){json_object_put(a);return fail("storage_error");}int rc;size_t total=0;
 while((rc=sqlite3_step(q))==SQLITE_ROW){
  const char *source=(const char*)sqlite3_column_text(q,0),*package=(const char*)sqlite3_column_text(q,1),*version=(const char*)sqlite3_column_text(q,2);char identity[65];package_identity(source,package,identity);
  J *active=get(e->active,identity);if(!eq(str(active,"version"),version)||!eq(str(active,"host"),"node-dsh"))continue;
  const char *raw=(const char*)sqlite3_column_text(q,3);J *manifest=dunlin_json_parse(raw,strlen(raw)),*client=get(manifest,"client");if(!client){json_object_put(manifest);continue;}
  raw=(const char*)sqlite3_column_text(q,5);J *files=dunlin_json_parse(raw,strlen(raw));const char *path=(const char*)sqlite3_column_text(q,4);
  char *code=client_manifest_valid(manifest)&&dc_package_verify(path,files)?dc_package_read_text(path,files,str(client,"entry")):NULL;
  J *repairs=json_object_new_array();char upstream_hash[65]="";if(code)dc_sha256(code,strlen(code),upstream_hash);code=client_repair(manifest,code,repairs);
  const char *schema=str(manifest,"clientDataSchema");
  char storage_scope[72];
  snprintf(storage_scope,sizeof storage_scope,"%s:%s",schema?"schema":"digest",
      schema?schema:(const char*)sqlite3_column_text(q,6));
  J *client_slots=json_object_get(get(get(manifest,"client"),"slots"));json_object_put(files);json_object_put(manifest);
  if(!code){
   json_object_put(repairs);json_object_put(client_slots);J *params=json_object_new_object();json_object_object_add(params,"id",json_object_new_string(identity));J *stopped=worker_request(s,e->dsh,"plugins.deactivate",params,hooks);json_object_put(params);
   int cleaned=stopped&&json_object_get_boolean(get(stopped,"ok"));json_object_put(stopped);
   if(!cleaned)host_fault(s,e,"node-dsh","client_integrity_cleanup_failed");
   fault(s,source,package,version,"client","extension_client_integrity_failed");continue;
  }
  total+=strlen(code);if(total>33554432||json_object_array_length(a)>=32){json_object_put(repairs);json_object_put(client_slots);free(code);sqlite3_finalize(q);json_object_put(a);return fail("extension_client_limit");}
  J *o=json_object_new_object();json_object_object_add(o,"source",json_object_new_string(source));json_object_object_add(o,"package",json_object_new_string(package));json_object_object_add(o,"version",json_object_new_string(version));json_object_object_add(o,"runtimeID",json_object_new_string(identity));json_object_object_add(o,"instance",json_object_get(get(active,"instance")));json_object_object_add(o,"digest",json_object_new_string((const char*)sqlite3_column_text(q,6)));json_object_object_add(o,"code",json_object_new_string(code));json_object_object_add(o,"slots",client_slots);json_object_object_add(o,"storageScope",json_object_new_string(storage_scope));json_object_object_add(o,"clientRepairs",repairs);json_object_object_add(o,"upstreamClientSHA256",json_object_new_string(upstream_hash));json_object_object_add(o,"presentationPublisher",json_object_new_boolean(presentation_client(package,upstream_hash)));free(code);
  raw=(const char*)sqlite3_column_text(q,7);json_object_object_add(o,"config",dunlin_json_parse(raw,strlen(raw)));json_object_array_add(a,o);
 }
 sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return fail("storage_error");}return reply(1,NULL,a);
}
/* Freeze real upstream prompt contributions with their C-owned package and
 * configuration identities. Called only at native model admission/resume. */
static J *context_snapshot_unlocked(dc_store *s,const char *chat){
 dc_extensions_enforce(s,NULL);extension_state *e=state(s);J *owners=json_object_new_array(),*first=NULL;sqlite3_stmt *q=prep(s,"SELECT v.source,v.package,v.version,v.digest,coalesce(c.config,'{}') FROM extension_versions v JOIN extension_bindings b ON b.source=v.source AND b.package=v.package AND b.version=v.version LEFT JOIN extension_configuration c ON c.source=v.source AND c.package=v.package AND c.version=v.version WHERE b.enabled=1 AND v.quarantined=0 ORDER BY v.source,v.package,v.version");if(!q){json_object_put(owners);return NULL;}
 while(sqlite3_step(q)==SQLITE_ROW){const char *source=(const char*)sqlite3_column_text(q,0),*package=(const char*)sqlite3_column_text(q,1);char identity[65];package_identity(source,package,identity);J *active=get(e->active,identity);if(!eq(str(active,"host"),"node-dsh")||!eq(str(active,"version"),(const char*)sqlite3_column_text(q,2)))continue;
  J *row=json_object_new_object();const char *keys[]={"source","package","version","digest"};for(int i=0;i<4;i++)json_object_object_add(row,keys[i],json_object_new_string((const char*)sqlite3_column_text(q,i)));const char *raw=(const char*)sqlite3_column_text(q,4);char hash[65];dc_sha256(raw,strlen(raw),hash);json_object_object_add(row,"configurationHash",json_object_new_string(hash));if(!first)first=row;json_object_array_add(owners,row);
 }sqlite3_finalize(q);
 J *out=json_object_new_object();json_object_object_add(out,"owners",owners);json_object_object_add(out,"text",json_object_new_string(""));if(!first)return out;
 J *r=json_object_new_object();const char *keys[]={"source","package","version"};for(size_t i=0;i<3;i++)json_object_object_add(r,keys[i],json_object_get(get(first,keys[i])));json_object_object_add(r,"chat",json_object_new_string(chat));json_object_object_add(r,"command",json_object_new_string("ui.context"));json_object_object_add(r,"arguments",json_object_new_object());J *result=command(s,r,NULL);json_object_put(r);J *body=get(get(result,"data"),"data");const char *text=str(body,"text");if(!json_object_get_boolean(get(result,"ok"))||!text||strlen(text)>65536){json_object_put(result);json_object_put(out);return NULL;}json_object_object_add(out,"text",json_object_new_string(text));json_object_put(result);return out;
}
#include "extension_fork.inc"
#include "extension_ui.inc"
#include "extension_native_jobs.inc"
#include "extension_native.inc"
#include "extension_shutdown.inc"
typedef struct {
 sqlite3_int64 revision;
 int isolate_network;
 int isolate_rate_limit;
} extension_fault_classification;

static int read_fault_classification(dc_store *s,extension_fault_classification *policy){
 sqlite3_stmt *q=prep(s,"SELECT revision,isolate_network,isolate_rate_limit FROM extension_fault_classification WHERE singleton=1");
 int found=q&&sqlite3_step(q)==SQLITE_ROW;
 if(found)*policy=(extension_fault_classification){sqlite3_column_int64(q,0),sqlite3_column_int(q,1),sqlite3_column_int(q,2)};
 sqlite3_finalize(q);
 return found;
}

static int apply_fault_classification(dc_store *s,const char *category){
 int network=eq(category,"network_timeout")||eq(category,"network_unavailable");
 if(!network&&!eq(category,"rate_limited"))return 0;
 extension_fault_classification policy;
 if(!read_fault_classification(s,&policy))return 0;
 return network?policy.isolate_network:policy.isolate_rate_limit;
}

static J *fault_classification_reply(const extension_fault_classification *policy){
 J *data=json_object_new_object();
 if(!data)return fail("out_of_memory");
 json_object_object_add(data,"revision",json_object_new_int64(policy->revision));
 json_object_object_add(data,"isolateNetworkFailure",json_object_new_boolean(policy->isolate_network));
 json_object_object_add(data,"isolateRateLimit",json_object_new_boolean(policy->isolate_rate_limit));
 return reply(1,NULL,data);
}

static J *get_fault_classification(dc_store *s){
 extension_fault_classification policy;
 return read_fault_classification(s,&policy)?fault_classification_reply(&policy):fail("extension_fault_policy_unavailable");
}

static J *set_fault_classification(dc_store *s,J *request){
 J *expected=get(request,"expectedRevision"),*network=get(request,"isolateNetworkFailure"),*rate=get(request,"isolateRateLimit");
 if(!json_object_is_type(expected,json_type_int)||json_object_get_int64(expected)<1||
    json_object_get_uint64(expected)>INT64_MAX||!json_object_is_type(network,json_type_boolean)||
    !json_object_is_type(rate,json_type_boolean))return fail("invalid_extension_fault_policy");
 if(!sqlite3_get_autocommit(s->db)||!sql(s,"BEGIN IMMEDIATE"))return fail("extension_fault_policy_unavailable");
 extension_fault_classification current;
 if(!read_fault_classification(s,&current)){sql(s,"ROLLBACK");return fail("extension_fault_policy_unavailable");}
 if(current.revision!=json_object_get_int64(expected)){sql(s,"ROLLBACK");return fail("extension_fault_policy_changed");}
 if(current.revision==INT64_MAX){sql(s,"ROLLBACK");return fail("extension_fault_policy_unavailable");}
 extension_fault_classification next={current.revision+1,json_object_get_boolean(network),json_object_get_boolean(rate)};
 sqlite3_stmt *q=prep(s,"UPDATE extension_fault_classification SET revision=?,isolate_network=?,isolate_rate_limit=? WHERE singleton=1 AND revision=?");
 if(q){
  sqlite3_bind_int64(q,1,next.revision);sqlite3_bind_int(q,2,next.isolate_network);
  sqlite3_bind_int(q,3,next.isolate_rate_limit);sqlite3_bind_int64(q,4,current.revision);
 }
 int ok=step(q)&&sqlite3_changes(s->db)==1;
 extension_fault_classification saved;
 ok=ok&&read_fault_classification(s,&saved)&&saved.revision==next.revision&&
    saved.isolate_network==next.isolate_network&&saved.isolate_rate_limit==next.isolate_rate_limit;
 if(!ok||!sql(s,"COMMIT")){sql(s,"ROLLBACK");return fail("extension_fault_policy_unavailable");}
 return fault_classification_reply(&saved);
}

static int fault_positive_argument(J *request,const char *name,sqlite3_int64 *value){
 J *input=NULL;
 *value=0;
 if(!json_object_object_get_ex(request,name,&input))return 1;
 if(!json_object_is_type(input,json_type_int)||json_object_get_uint64(input)>INT64_MAX)return 0;
 *value=json_object_get_int64(input);
 return *value>0;
}

static J *fault_log_status(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT rotated_count,capture_failures,EXISTS(SELECT id FROM extension_faults "
                        "WHERE id>p.legacy_through AND id NOT IN (" FAULT_PINNED_IDS ") ORDER BY id DESC LIMIT 1 OFFSET ?1) "
                        "FROM extension_fault_policy p WHERE singleton=1");
 if(q)sqlite3_bind_int(q,1,FAULT_LOG_LIMIT);
 int rc=q?sqlite3_step(q):SQLITE_ERROR;
 sqlite3_int64 rotated=rc==SQLITE_ROW?sqlite3_column_int64(q,0):0;
 sqlite3_int64 captured=rc==SQLITE_ROW?sqlite3_column_int64(q,1):0;
 int pending=rc==SQLITE_ROW&&sqlite3_column_int(q,2);
 sqlite3_finalize(q);
 extension_state *e=s->extensions;
 sqlite3_int64 unpersisted=e?e->unpersisted_fault_captures:0;
 captured=captured>INT64_MAX-unpersisted?INT64_MAX:captured+unpersisted;
 J *meta=json_object_new_object();
 json_object_object_add(meta,"rotatedCount",json_object_new_int64(rotated));
 json_object_object_add(meta,"captureFailureCount",json_object_new_int64(captured));
 json_object_object_add(meta,"rotationPending",json_object_new_boolean(pending));
 return meta;
}

static J *fault_log(dc_store *s,J *request){
 sqlite3_int64 before,exact,limit;
 if(!fault_positive_argument(request,"beforeID",&before)||!fault_positive_argument(request,"faultID",&exact)||
    !fault_positive_argument(request,"limit",&limit)||limit>FAULT_LOG_LIMIT||(exact&&(before||limit)))
  return fail("invalid_extension_fault_cursor");
 if(!limit)limit=exact?1:FAULT_LOG_LIMIT;
 sqlite3_stmt *q=prep(s,
  "SELECT f.id,f.source,f.package,f.version,f.phase,f.error,f.created,d.diagnostic,"
  "p.digest,f.platform,f.host,f.environment_generation,f.call_id,c.status,f.stop_result,f.isolation_result FROM extension_faults f "
  "LEFT JOIN extension_fault_details d ON d.fault=f.id "
  "LEFT JOIN extension_fault_package_digests p ON p.fault=f.id "
  "LEFT JOIN extension_fault_capture_status c ON c.fault=f.id "
  "WHERE f.id>=?1 AND f.id<=?2 ORDER BY f.id DESC LIMIT ?3");
 if(q){
  sqlite3_bind_int64(q,1,exact?exact:1);
  sqlite3_bind_int64(q,2,exact?exact:before?before-1:INT64_MAX);
  sqlite3_bind_int64(q,3,limit+1);
 }
 J *rows=json_object_new_array();
 static const char *const keys[]={"id","source","package","version","phase","error","created"};
 static const char *const context_keys[]={"packageDigest","platform","host","environmentGeneration","callID"};
 int rc=SQLITE_ERROR;
 sqlite3_int64 last=0,next=0;
 while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
  if(json_object_array_length(rows)==(size_t)limit){next=last;rc=SQLITE_DONE;break;}
  last=sqlite3_column_int64(q,0);
  J *row=json_object_new_object();
  for(int i=0;i<7;i++){
   json_object_object_add(row,keys[i],i==0||i==6?json_object_new_int64(sqlite3_column_int64(q,i)):
                          json_object_new_string((const char*)sqlite3_column_text(q,i)));
  }
  const char *diagnostic=(const char*)sqlite3_column_text(q,7);
  const char *status=(const char*)sqlite3_column_text(q,13);
  int bytes=sqlite3_column_bytes(q,7);
  if(diagnostic&&bytes>FAULT_DIAGNOSTIC_BYTES){diagnostic=NULL;status="oversized";}
  if(diagnostic&&((size_t)bytes!=strlen(diagnostic)||
     (bytes&&eq((const char*)sqlite3_column_text(q,4),"client")&&!safe_client_diagnostic(diagnostic)))){
   diagnostic=NULL;status="redacted";
  }
  json_object_object_add(row,"diagnostic",json_object_new_string(diagnostic?diagnostic:""));
  if(status)json_object_object_add(row,"diagnosticStatus",json_object_new_string(status));
  const char *stop=(const char*)sqlite3_column_text(q,14),*isolation=(const char*)sqlite3_column_text(q,15);
  if(stop)json_object_object_add(row,"stopResult",json_object_new_string(stop));
  if(isolation)json_object_object_add(row,"isolationResult",json_object_new_string(isolation));
  for(int i=0;i<5;i++){
   int column=i+8;
   if(i==3){
    if(sqlite3_column_type(q,column)==SQLITE_INTEGER)
     json_object_object_add(row,context_keys[i],json_object_new_int64(sqlite3_column_int64(q,column)));
   }else{
    const unsigned char *value=sqlite3_column_text(q,column);
    if(value)json_object_object_add(row,context_keys[i],json_object_new_string((const char*)value));
   }
  }
  json_object_array_add(rows,row);
 }
 sqlite3_finalize(q);
 J *out;
 if(rc==SQLITE_DONE)out=reply(1,NULL,rows);
 else{json_object_put(rows);out=fail("storage_error");}
 J *meta=fault_log_status(s);
 if(rc==SQLITE_DONE&&next)json_object_object_add(meta,"nextBeforeID",json_object_new_int64(next));
 json_object_object_add(out,"faultLog",meta);
 return out;
}

#include "extension_workbench.inc"
J *dc_extensions_read(dc_store *reader,J *request){
 const char *op=str(request,"op");
 if(!reader||!reader->db||reader->lock!=-1||reader->extensions||
    sqlite3_db_readonly(reader->db,"main")!=1||!sqlite3_get_autocommit(reader->db))
  return fail("extension_reader_unavailable");
 if(!eq(op,"extensions.list")&&!eq(op,"extensions.config.get")&&!eq(op,"extensions.faults")&&
    !eq(op,"extensions.faultPolicy.get")&&!eq(op,"extensions.switches")&&
    !eq(op,"compat.status")&&!eq(op,"compat.transitions")&&!eq(op,"extensions.clientSummary")&&
    !eq(op,"extensions.clientView"))
  return fail("unsupported_read_view");

 /* 仅借当前只读连接，清单、版本和配置依赖在同一快照内求值。
  * 不进入通用请求分发，不共享写进程的实例，也不做启动恢复。 */
 dc_store view={.directory=reader->directory,.db=reader->db,.lock=-1};
 if(!sql(&view,"BEGIN"))return fail("extension_reader_unavailable");
 extension_state *e=state(&view);
 J *result=NULL;
 if(e){
#ifdef DUNLIN_WITH_DSH
  /* 只登记静态适配器的版本信息和函数表，不探测或准备运行环境。 */
  extern void dc_desktop_install_dsh(dc_store *);
  dc_desktop_install_dsh(&view);
#endif
  if(eq(op,"extensions.list"))result=inventory(&view);
  else if(eq(op,"extensions.clientSummary"))result=client_saved_summary(&view,request);
  else if(eq(op,"extensions.clientView"))result=workbench_read(&view,request);
  else if(eq(op,"extensions.config.get")){
   result=configuration_request(&view,request);
   J *data=get(result,"data");
   if(data)json_object_object_del(data,"config");
  }else if(eq(op,"extensions.faults")){
   result=fault_log(&view,request);
   J *rows=get(result,"data");
   if(json_object_is_type(rows,json_type_array))
    for(size_t i=0;i<json_object_array_length(rows);i++)
     json_object_object_del(json_object_array_get_idx(rows,i),"diagnostic");
  }else if(eq(op,"extensions.faultPolicy.get"))result=get_fault_classification(&view);
  else if(eq(op,"extensions.switches"))result=switch_history(&view,request);
  else if(eq(op,"compat.status"))result=environment(&view);
  else if(eq(op,"compat.transitions"))result=compat_transition_history(&view,e);
  /* dc_extensions_close 会结算终端和调用记录。空读者只释放本次分配的内存和锁。 */
  json_object_put(e->active);
  extension_mutex_destroy(&e->mutex);
  free(e);
 }
 if(!sql(&view,"ROLLBACK")){json_object_put(result);return fail("extension_reader_unavailable");}
 return result?result:fail("extension_reader_unavailable");
}

static J *request_unlocked(dc_store *s,J *r,const dc_hooks *hooks){
 const char *op=str(r,"op");if(!op)return fail("invalid_extension_request");extension_state *e=state(s);if(!e)return fail("out_of_memory");
 if(eq(op,"extensions.quiesce"))return quiesce(s,r,hooks);
 if(eq(op,"extensions.faultPolicy.get"))return get_fault_classification(s);
 if(eq(op,"extensions.faultPolicy.set"))return set_fault_classification(s,r);
 if(eq(op,"extensions.switches"))return switch_history(s,r);
 if(eq(op,"extensions.switchRollback"))return switch_rollback(s,r,hooks);
 if(eq(op,"extensions.clientContext")||eq(op,"extensions.clientAction")||eq(op,"extensions.settings.apply"))return client_native(s,r,hooks);
 if(eq(op,"extensions.assets")){const char *path=str(r,"path");if(!path||strlen(path)>=PATH_MAX||path[0]!='/')return fail("invalid_assets_path");free(e->assets);e->assets=strdup(path);return environment(s);}
 if(eq(op,"extensions.uninstall"))return uninstall(s,r,hooks);
 if(eq(op,"extensions.restore"))return restore(s,e,r,hooks);
 if(eq(op,"compat.status"))return environment(s);
 if(eq(op,"compat.plan")){
  const char *error=NULL;
  J *plan=compat_build_plan(s,e,r,&error);
  return plan?reply(1,NULL,plan):fail(error);
 }
 if(eq(op,"compat.switch"))return compat_reviewed_switch(s,e,r,hooks);
 if(eq(op,"compat.transitions"))return compat_transition_history(s,e);
 if(eq(op,"compat.detect")){
  if(!e->detect)return fail("dsh_detector_unavailable");
  if(!e->assets)return fail("compatibility_assets_missing");
  char *error=NULL,*actual=NULL;
  const char *root=e->managed_assets?e->managed_assets:e->assets;
  int found=e->detect(s->directory,root,str(r,"node"),hooks,&error,&actual);
  const char *disposition=found?"reuse":eq(error,"engine_download_required")?"download":eq(error,"engine_upgrade_confirmation_required")?"outdated":NULL;
  if(eq(disposition,"outdated")){
   sqlite3_stmt *q=prep(s,"INSERT OR REPLACE INTO compatibility_candidate(singleton,path) VALUES(1,?)");
   if(q)bind(q,1,str(r,"node"));step(q);
  }
  if(!found&&!eq(error,"cancelled")&&!eq(disposition,"download")){
   sqlite3_stmt *q=prep(s,"UPDATE compatibility_environment SET state=CASE WHEN desired OR state='outdated' THEN state ELSE ? END,error=?");
   if(q){bind(q,1,disposition?"outdated":"faulted");bind(q,2,error);}step(q);
  }
  J *out;
  if(disposition){
   J *info=json_object_new_object();
   json_object_object_add(info,"action",json_object_new_string(disposition));
   json_object_object_add(info,"node",json_object_new_string(actual?actual:""));
   char canonical[PATH_MAX];
   dc_environment_release legacy;
   const dc_environment_release *release=realpath(root,canonical)?compat_resolve_release(e,canonical,&legacy):NULL;
   json_object_object_add(info,"baseline",json_object_new_string(release?release->baseline:e->provider->baseline));
   out=reply(1,NULL,info);
  }else out=fail(error?error:"compatibility_prepare_failed");
  free(error);free(actual);return out;
 }
 if(eq(op,"compat.enable")){
  if(!e->provider)return fail("dsh_adapter_not_built");
  const char *requested=str(r,"node");
  if(dc_worker_alive(e->dsh)){
   char selected[PATH_MAX];
   if(!requested||!*requested||(realpath(requested,selected)&&eq(selected,e->node)))return environment(s);
   return fail("compatibility_switch_review_required");
  }
  if(!e->assets)return fail("compatibility_assets_missing");
  sqlite3_stmt *q=prep(s,"SELECT desired FROM compatibility_environment WHERE singleton=1");
  int resume=q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0);
  sqlite3_finalize(q);
  int64_t profile=compat_active_profile(s);
  if(profile<0)return fail("compatibility_profile_unavailable");
  J *saved=resume||profile?compat_stored_identity(s):NULL;
  if(profile&&!saved)return fail("compatibility_profile_unavailable");
#ifdef __APPLE__
  /* 仅恢复必须带有此前确认的引擎、路径和资源摘要。缺失身份时不得退化为初次启用。 */
  if(json_object_get_boolean(get(r,"resumeOnly"))&&(!resume||!saved)){
   json_object_put(saved);return fail("compatibility_saved_identity_unavailable");
  }
#endif
  const char *asset_digest=str(saved,"assetDigest");
  const char *root=e->assets;
  char *managed_root=NULL;
  J *expected=NULL;
  int bundled_equivalence=0;
  if(saved){
   if(!compat_assets_eligible(s,saved)){json_object_put(saved);return fail("compatibility_asset_release_unavailable");}
   expected=compatibility_identity(s,e,requested&&*requested?requested:str(saved,"path"),asset_digest);
   if(!expected||!json_object_equal(saved,expected)){
    bundled_equivalence=expected&&compat_bundled_resigning_equivalent(saved,expected);
    if(!bundled_equivalence){json_object_put(expected);json_object_put(saved);return fail("compatibility_saved_identity_changed");}
   }
   requested=str(saved,"path");
   if(asset_digest){
    root=str(saved,"assets");
    managed_root=strdup(root);
    if(!managed_root){json_object_put(expected);json_object_put(saved);return fail("out_of_memory");}
   }
  }
  char *error=NULL,*actual=NULL;
  dc_worker *next=NULL;
  if(profile){
   char home[PATH_MAX];
   int fd=e->prepare_profile?compat_profile_home(s,profile,0,home,NULL):-1;
   int data=fd>=0?compat_private_directory(fd,".dsh"):-1;
   if(fd>=0)close(fd);
   if(data>=0){
    close(data);
    next=e->prepare_profile(s->directory,root,requested,home,hooks,&error,&actual);
   }else error=strdup("compatibility_profile_unavailable");
  }else next=e->provider->prepare(s->directory,root,requested,
       !saved&&json_object_get_boolean(get(r,"confirmUpgrade")),hooks,&error,&actual);
  if(next&&compat_cancelled(hooks)){
   dc_worker_close(next);free(error);free(actual);free(managed_root);json_object_put(expected);json_object_put(saved);return fail("cancelled");
  }
  if(!next){
   if(!eq(error,"cancelled")){
    q=prep(s,"UPDATE compatibility_environment SET state=CASE WHEN desired OR state='outdated' THEN state WHEN ?='engine_upgrade_confirmation_required' THEN 'outdated' ELSE 'faulted' END,error=?");
    if(q){bind(q,1,error);bind(q,2,error);}step(q);
   }
   J *out=fail(error?error:"compatibility_prepare_failed");
   free(error);free(actual);free(managed_root);json_object_put(expected);json_object_put(saved);return out;
  }
  free(error);
  J *identity=compatibility_identity(s,e,actual,asset_digest);
  int match=identity&&(!expected||json_object_equal(identity,expected))&&compat_assets_eligible(s,identity);
  J *out=NULL;
  if(!match)out=fail("compatibility_candidate_identity_changed");
  else if(!stop_dsh_environment(s,e)){
   sql(s,"UPDATE compatibility_environment SET state='faulted',error='environment_shutdown_receipt_unknown'");
   out=fail("environment_shutdown_receipt_unknown");
  }else if(!compat_publish_initial(s,bundled_equivalence?saved:identity))out=fail("storage_error");
  else{
   e->dsh=next;next=NULL;
   free(e->node);e->node=actual;actual=NULL;
   e->managed_assets=managed_root;managed_root=NULL;
   if(bundled_equivalence)e->observed_bundled_identity=json_object_get(identity);
   compat_prepare_script_image(e,identity);
   out=environment(s);
  }
  json_object_put(expected);json_object_put(saved);json_object_put(identity);dc_worker_close(next);free(actual);free(managed_root);
  return out;
 }
 if(eq(op,"compat.disable")){int stopped=stop_dsh_environment(s,e);if(!sql(s,stopped?"UPDATE compatibility_environment SET desired=0,state='off',error=''":"UPDATE compatibility_environment SET desired=0,state='faulted',error='environment_shutdown_receipt_unknown'"))return fail("storage_error");return stopped?environment(s):fail("environment_shutdown_receipt_unknown");}
 if(eq(op,"python.configure"))return configure_python(s,e,r,hooks);
 if(eq(op,"python.disable")){if(!sql(s,"UPDATE extension_python SET desired=0"))return fail("storage_error");stop_host_python(e);return reply(1,NULL,json_object_new_object());}
 if(eq(op,"python.status")){
  int healthy=dc_worker_alive(e->python_worker);
  J *o=json_object_new_object();
  json_object_object_add(o,"healthy",json_object_new_boolean(healthy));
  json_object_object_add(o,"executable",json_object_new_string(e->python?e->python:""));
  if(healthy&&e->python_runtime_digest[0])
   json_object_object_add(o,"managedRuntimeDigest",json_object_new_string(e->python_runtime_digest));
  return reply(1,NULL,o);
 }
 if(eq(op,"extensions.list"))return inventory(s);
 if(eq(op,"extensions.clients"))return clients(s,hooks);
 if(eq(op,"extensions.workbenchCommands"))return workbench_command(s,r,hooks,0);
 if(eq(op,"extensions.workbenchCommand"))return workbench_command(s,r,hooks,1);
 if(eq(op,"extensions.clientSummary"))return client_saved_summary(s,r);
 if(eq(op,"extensions.clientFault")){
  const char *source=str(r,"source"),*package=str(r,"package"),*version=str(r,"version");if(!id(source)||!id(package)||!id(version))return fail("invalid_client_fault");
  char identity[65];package_identity(source,package,identity);J *active=get(e->active,identity);if(!eq(str(active,"version"),version)||!eq(str(active,"host"),"node-dsh")||(get(r,"instance")&&!eq(str(r,"instance"),str(active,"instance"))))return fail("stale_client_fault");
  J *disable=json_object_new_object();json_object_object_add(disable,"source",json_object_new_string(source));json_object_object_add(disable,"package",json_object_new_string(package));json_object_object_add(disable,"version",json_object_new_string(version));json_object_object_add(disable,"enabled",json_object_new_boolean(0));J *result=activate(s,disable,hooks);json_object_put(disable);
  int stopped=json_object_get_boolean(get(result,"ok"));json_object_put(result);if(!stopped)host_fault(s,e,"node-dsh","client_cleanup_failed");
  sqlite3_int64 fault_id=fault(s,source,package,version,"client","client_surface_failed");
  if(!fault_id)return fail("storage_error");
  fault_client_diagnostic(s,fault_id,r);return inventory(s);
 }

 if(eq(op,"extensions.import")){const char *path=str(r,"path");char canonical[PATH_MAX],digest[65],source[80];if(!path||!realpath(path,canonical))return fail("invalid_extension_directory");dc_sha256(canonical,strlen(canonical),digest);snprintf(source,sizeof source,"local:%s",digest);return dc_extension_import(s,source,canonical,NULL);}
 if(eq(op,"extensions.bind"))return activate(s,r,hooks);
 if(eq(op,"extensions.themes"))return themes(s,hooks);
 if(eq(op,"extensions.presentation.read")){dc_extensions_enforce(s,hooks);return presentation_read(s);}
 if(eq(op,"extensions.presentation.write"))return presentation_write(s,r);
 if(eq(op,"extensions.recover"))return recover(s,r,hooks);
 if(eq(op,"extensions.clientStorage.read")||eq(op,"extensions.clientStorage.write"))return client_storage(s,r);
 if(eq(op,"extensions.config.get")||eq(op,"extensions.config.save"))return configuration_request(s,r);
 if(eq(op,"extensions.tools"))return model_tools(s,hooks);
 if(eq(op,"extensions.command"))return command(s,r,hooks);
 if(eq(op,"extensions.contributions")){dc_extensions_enforce(s,hooks);J *a=json_object_new_array();dc_worker *hosts[2+EXTENSION_SANDBOX_LIMIT];size_t count=extension_workers(e,hosts);for(size_t i=0;i<count;i++){if(!dc_worker_alive(hosts[i]))continue;J *params=json_object_new_object(),*result=worker_request(s,hosts[i],"plugins.contributions",params,hooks);json_object_put(params);J *data=get(result,"data");if(!result||!json_object_get_boolean(get(result,"ok"))||!json_object_is_type(data,json_type_array)){json_object_put(result);json_object_put(a);return fail("extension_contributions_failed");}for(size_t j=0;j<json_object_array_length(data);j++){J *item=json_object_array_get_idx(data,j);if(active_worker_contribution(e,hosts[i],item))json_object_array_add(a,json_object_get(item));}json_object_put(result);}return reply(1,NULL,a);}
 if(eq(op,"extensions.faults"))return fault_log(s,r);
 return fail("unsupported_extension_operation");
}
char *dc_extensions_call(dc_store *s,const char *raw,const dc_hooks *hooks){if(!s||!raw||strlen(raw)>1048576)return NULL;J *r=dunlin_json_parse(raw,strlen(raw)),*out=json_object_is_type(r,json_type_object)?dc_extensions_request(s,r,hooks):fail("invalid_extension_json");char *result=out?strdup(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(out);json_object_put(r);return result;}

/* Public admission points serialize the one shared optional host. Store-local
 * SQL and model state remain on the calling store's independent connection. */
int dc_extensions_register_detector(dc_store *s,dc_environment_detector detector){
 void *scope=dc_extensions_scope_enter(s);if(!scope)return 0;
 extension_state *e=state(s);int ok=e&&e->provider&&!e->dsh&&detector;
 if(ok)e->detect=detector;
 dc_extensions_scope_leave(scope);return ok;
}
int dc_extensions_register_profile_preparer(dc_store *s,dc_environment_profile_preparer prepare){
 extension_state *e=dc_extensions_scope_enter(s);if(!e)return 0;
 int ok=e->provider&&!e->dsh&&prepare;
 if(ok)e->prepare_profile=prepare;
 dc_extensions_scope_leave(e);return ok;
}
int dc_extensions_register_environment(dc_store *s,const dc_environment_provider_v1 *provider){void *scope=dc_extensions_scope_enter(s);if(!scope)return 0;int out=register_environment_unlocked(s,provider);dc_extensions_scope_leave(scope);return out;}
int dc_extensions_register_release_resolver(dc_store *s,dc_environment_release_resolver resolve,
    dc_environment_release_supported supports){
 extension_state *e=dc_extensions_scope_enter(s);
 if(!e)return 0;
 int ok=e->provider&&!e->dsh&&resolve&&supports;
 if(ok){e->resolve_release=resolve;e->supports_release=supports;}
 dc_extensions_scope_leave(e);
 return ok;
}
static int register_compatibility_assets(dc_store *s,const char *directory,const char *digest,const char *version){
 extension_state *e=dc_extensions_scope_enter(s);
 if(!e)return 0;
 int ok=e->provider&&compat_register_assets(s,e,directory,digest,version);
 dc_extensions_scope_leave(e);
 return ok;
}
int dc_extensions_register_compatibility_assets(dc_store *s,const char *directory,const char *digest){
 return register_compatibility_assets(s,directory,digest,NULL);
}
int dc_extensions_register_compatibility_release(dc_store *s,const char *directory,
    const char *digest,const char *version){
 return version&&*version&&register_compatibility_assets(s,directory,digest,version);
}
const char *dc_extension_gate(dc_store *s,J *engines,const char *kind){void *scope=dc_extensions_scope_enter(s);if(!scope)return "extension_state_unavailable";const char *out=gate_unlocked(s,engines,kind);dc_extensions_scope_leave(scope);return out;}
J *dc_extension_import(dc_store *s,const char *source,const char *path,J *expected){void *scope=dc_extensions_scope_enter(s);if(!scope)return fail("extension_state_unavailable");J *out=import_unlocked(s,source,path,expected,NULL);dc_extensions_scope_leave(scope);return out;}
J *dc_extension_import_catalog(dc_store *s,const char *source,const char *path,J *expected,char **content_path){
 if(!s||!source||strncmp(source,"catalog:",8)||!expected||!content_path||sqlite3_get_autocommit(s->db))
  return fail("invalid_catalog_install_authority");
 *content_path=NULL;
 void *scope=dc_extensions_scope_enter(s);
 if(!scope)return fail("extension_state_unavailable");
 J *out=import_unlocked(s,source,path,expected,content_path);
 dc_extensions_scope_leave(scope);
 return out;
}
void dc_extensions_enforce(dc_store *s,const dc_hooks *hooks){void *scope=dc_extensions_scope_enter(s);if(!scope)return;enforce_unlocked(s,hooks);dc_extensions_scope_leave(scope);}
J *dc_extension_context_snapshot(dc_store *s,const char *chat){void *scope=dc_extensions_scope_enter(s);if(!scope)return NULL;J *out=context_snapshot_unlocked(s,chat);dc_extensions_scope_leave(scope);return out;}
J *dc_extensions_request(dc_store *s,J *r,const dc_hooks *hooks){void *scope=dc_extensions_scope_enter(s);if(!scope)return fail("extension_state_unavailable");J *out=request_unlocked(s,r,hooks);dc_extensions_scope_leave(scope);return out;}
char *dc_extensions_call_with_resources(dc_store *s,const char *raw,const dc_hooks *hooks,
 const dc_worker_resource_input *resources,size_t count){
 if(!s||!raw||strlen(raw)>1048576)return NULL;
 J *request=dunlin_json_parse(raw,strlen(raw)),*out;
 if(!eq(str(request,"op"),"extensions.command")||!resources||!count||count>DC_WORKER_RESOURCE_GRANTS_MAX)
  out=fail("invalid_extension_resource_request");
 else{
  void *scope=dc_extensions_scope_enter(s);
  out=scope?command_inner(s,request,hooks,resources,count,0,COMMAND_DIRECT):fail("extension_state_unavailable");
  dc_extensions_scope_leave(scope);
 }
 char *result=out?strdup(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN)):NULL;
 json_object_put(out);
 json_object_put(request);
 return result;
}
