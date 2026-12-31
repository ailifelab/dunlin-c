#define _POSIX_C_SOURCE 200809L
#include <dunlin/compact/runtime.h>
#include <dunlin/compact/session.h>
#include <dunlin/compact/http.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static dunlin_runtime *sibling;
static const char *expected_history;
static const char *forbidden_history;
static int interrupt_after_unlink;
static unsigned calls;

void dunlin_test_purge_after_unlink(void)
{
    if (interrupt_after_unlink) _exit(86);
}

static dunlin_http_result post(void *unused, const dunlin_http_request *request, long *status)
{
    (void)unused;
    if (expected_history) assert(strstr(request->json, expected_history));
    if (forbidden_history) assert(!strstr(request->json, forbidden_history));
    if (sibling) {
        dunlin_session_purge_preview preview;
        assert(dunlin_preview_session_purge(sibling, "person-a", &preview) == DUNLIN_SESSION_PURGE_BUSY);
    }
    ++calls;
    const char wire[] = "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"fixture reply\"},\"finish_reason\":\"stop\"}]}";
    *status = 200;
    return request->body(request->user, wire, strlen(wire)) ? DUNLIN_HTTP_OK : DUNLIN_HTTP_FAILED;
}

static const dunlin_http_v1 transport = {post, NULL};

static void configuration(const char *path, const char *directory, int models)
{
    FILE *file = fopen(path, "w");
    assert(file);
    fprintf(file, "{\"base_url\":\"http://fixture/v1\",\"model\":\"alpha\",\"workspace\":\"work\","
                  "\"session_dir\":\"%s\",\"stream\":false", directory);
    if (models) {
        fputs(",\"models\":{\"alpha\":{\"base_url\":\"http://fixture/v1\",\"model\":\"alpha\"}", file);
        if (models == 2) fputs(",\"beta\":{\"base_url\":\"http://fixture/v1\",\"model\":\"beta\"}", file);
        fputc('}', file);
    }
    assert(fputs("}\n", file) >= 0 && !fclose(file));
}

static dunlin_runtime *open_runtime(const char *path, const char *person)
{
    char error[256];
    dunlin_runtime *r = dunlin_open_with_transports(path, NULL, &transport, NULL, error, sizeof error);
    if (!r) fprintf(stderr, "%s\n", error);
    assert(r && dunlin_set_session_owner(r, person));
    return r;
}

static void run(dunlin_runtime *r, const char *id, const char *input)
{
    ah_result result = dunlin_turn_for_model(r, NULL, id, input, NULL, NULL);
    if (result.status != AH_DONE) fprintf(stderr, "turn status %d: %s\n", result.status, result.text);
    assert(result.status == AH_DONE);
    free(result.text);
}

static char *events(dunlin_runtime *r, const char *id)
{
    struct json_object *view = dunlin_session_events(r, id, NULL, 0);
    if (!view) return NULL;
    char *text = strdup(json_object_to_json_string_ext(view, JSON_C_TO_STRING_PLAIN));
    json_object_put(view);
    return text;
}

static void retained(dunlin_runtime *r, const char *id, const char *marker, const char *unrelated)
{
    char *text = events(r, id);
    assert(text && strstr(text, marker) && (!unrelated || !strstr(text, unrelated)));
    assert(!strstr(text, "_dunlin_person_owner"));
    free(text);
}

static void storage_id(dunlin_runtime *r, const char *conversation, char out[65])
{
    assert(dunlin_session_for_model(r, conversation, out, 65, NULL, 0));
}

static void temporary_copy(const char *id, char output[100])
{
    char path[100];
    snprintf(path, sizeof path, "sessions/%s.json", id);
    FILE *input = fopen(path, "r");
    assert(input);
    struct json_object *checkpoint = json_object_from_file(path), *owner, *conversation, *profile;
    assert(checkpoint && json_object_object_get_ex(checkpoint, "_dunlin_person_owner", &owner) &&
           !strcmp(json_object_get_string(owner), "person-a") &&
           json_object_object_get_ex(checkpoint, "_dunlin_conversation", &conversation) &&
           !strcmp(json_object_get_string(conversation), "generation-2") &&
           json_object_object_get_ex(checkpoint, "_dunlin_profile", &profile) &&
           strlen(json_object_get_string(profile)) == 64);
    json_object_put(checkpoint);
    snprintf(output, 100, "sessions/.%s.tmp", id);
    FILE *tmp = fopen(output, "w");
    assert(tmp);
    for (int c; (c = fgetc(input)) != EOF;) assert(fputc(c, tmp) != EOF);
    assert(!ferror(input) && !fclose(input) && !fclose(tmp));
    assert(!chmod(output, 0600));
}

static unsigned publications;

static void publish(void *context)
{
    ah_session_service *other = context;
    struct json_object *state = NULL;
    void *lease = NULL;
    assert(other->open(other->ctx, "other", &lease, &state) == AH_BUSY);
    assert(ah_session_read_snapshot(other, "sample", &state) == AH_BUSY);
    ++publications;
}

static void idle_gate(void)
{
    ah_session_service a, b;
    assert(!ah_linux_sessions(&a, "idle") && !ah_linux_sessions(&b, "idle"));
    assert(ah_session_publish_if_idle_v1(&a, NULL, &b) == AH_FAILED);
    assert(ah_session_publish_if_idle_v1(&a, publish, &b) == AH_DONE);
    void *lease = NULL;
    struct json_object *state = NULL;
    assert(b.open(b.ctx, "sample", &lease, &state) == AH_DONE && !state);
    assert(ah_session_publish_if_idle_v1(&a, publish, &b) == AH_BUSY);
    b.close(lease);
    const char *file = "idle/sample.json";
    assert(!symlink("missing", file));
    assert(ah_session_publish_if_idle_v1(&a, publish, &b) == AH_FAILED);
    assert(!unlink(file));
    const struct { const char *json; ah_status expected; } cases[] = {
        {"{", AH_FAILED}, {"{}", AH_FAILED}, {"[]", AH_FAILED},
        {"{\"pending\":null}", AH_UNKNOWN},
        {"{\"pending_arguments\":{}}", AH_UNKNOWN},
        {"{\"pending_operation\":\"lost\"}", AH_UNKNOWN},
        {"{\"active\":true}", AH_BUSY},
        {"{\"active\":false,\"version\":99,\"messages\":[],\"rounds\":0}", AH_FAILED},
        {"{\"active\":false,\"version\":1,\"messages\":[],\"rounds\":0}", AH_DONE}
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        FILE *f = fopen(file, "w");
        assert(f && fputs(cases[i].json, f) >= 0 && !fclose(f) && !chmod(file, 0600));
        assert(ah_session_publish_if_idle_v1(&a, publish, &b) == cases[i].expected);
    }
    assert(publications == 2);
    ah_linux_sessions_close(&a);
    ah_linux_sessions_close(&b);
}

int main(int argc, char **argv)
{
    assert((argc == 2 || (argc == 3 && !strcmp(argv[2], "--interrupt"))) &&
           !chdir(argv[1]) && !mkdir("work", 0700));
    idle_gate();
    configuration("config.json", "sessions", 2);
    dunlin_runtime *r = open_runtime("config.json", "person-a");
    sibling = open_runtime("config.json", "person-b");
    char alpha[65], beta[65], second[65], person_b[65];
    storage_id(r, "generation-1", alpha);
    run(r, "generation-1", "PERSON_A_FIRST_ALPHA");
    assert(dunlin_select_model(r, "beta", NULL, 0));
    storage_id(r, "generation-1", beta);
    run(r, "generation-1", "PERSON_A_REMOVED_MODEL");
    assert(dunlin_select_model(r, "alpha", NULL, 0));
    storage_id(r, "generation-2", second);
    run(r, "generation-2", "PERSON_A_SECOND_GENERATION");
    assert(!dunlin_close(sibling));
    sibling = NULL;
    assert(dunlin_set_session_owner(r, "person-b"));
    storage_id(r, "generation-1", person_b);
    assert(strcmp(alpha, person_b));
    forbidden_history = "PERSON_A_FIRST_ALPHA";
    run(r, "generation-1", "PERSON_B_FIRST");
    forbidden_history = NULL;
    retained(r, "generation-1", "PERSON_B_FIRST", "PERSON_A_FIRST_ALPHA");
    assert(dunlin_set_session_owner(r, NULL));
    assert(!events(r, "generation-1"));
    run(r, "legacy", "UNOWNED_LEGACY_MARKER");
    configuration("separate.json", "separate", 1);
    dunlin_runtime *c = open_runtime("separate.json", "person-c");
    run(c, "generation-1", "PERSON_C_OTHER_STORE");

    dunlin_session_purge_preview review, result;
    assert(dunlin_preview_session_purge(r, "person-a", &review) == DUNLIN_SESSION_PURGE_OK);
    assert(review.checkpoints == 3 && review.temporary_files == 0 && review.unresolved_files == 1);
    assert(dunlin_set_session_owner(r, "person-a"));
    expected_history = "PERSON_A_SECOND_GENERATION";
    forbidden_history = "PERSON_B_FIRST";
    run(r, "generation-2", "AFTER_FIRST_REVIEW");
    expected_history = forbidden_history = NULL;
    assert(dunlin_apply_session_purge(r, "person-a", "review-1", review.token, &result) == DUNLIN_SESSION_PURGE_STALE);
    retained(r, "generation-2", "AFTER_FIRST_REVIEW", "PERSON_B_FIRST");
    char temporary[100];
    temporary_copy(second, temporary);

    assert(!dunlin_close(r));
    configuration("config.json", "sessions", 1);
    r = open_runtime("config.json", "person-a");
    assert(!dunlin_select_model(r, "beta", NULL, 0));
    struct json_object *visible = dunlin_conversations(r);
    assert(visible && json_object_array_length(visible) == 2);
    json_object_put(visible);
    assert(dunlin_preview_session_purge(r, "person-a", &review) == DUNLIN_SESSION_PURGE_OK);
    assert(review.checkpoints == 3 && review.temporary_files == 1 && review.unresolved_files == 1);

    if (argc == 3) {
        pid_t child = fork();
        assert(child >= 0);
        if (!child) {
            interrupt_after_unlink = 1;
            dunlin_apply_session_purge(r, "person-a", "confirmed-cleanup", review.token, &result);
            _exit(1);
        }
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 86);
        assert(access(temporary, F_OK) != 0);
        assert(!dunlin_close(r));
        r = open_runtime("config.json", "person-a");
        assert(!dunlin_conversations(r));
        unsigned before = calls;
        ah_result blocked = dunlin_turn_for_model(r, NULL, "generation-1", "request while pending", NULL, NULL);
        assert(blocked.status == AH_BUSY && calls == before);
        free(blocked.text);
        ah_session_service gate_store;
        assert(!ah_linux_sessions(&gate_store, "sessions"));
        assert(ah_session_publish_if_idle_v1(&gate_store, publish, &gate_store) == AH_BUSY);
        assert(publications == 2);
        ah_linux_sessions_close(&gate_store);
        assert(dunlin_preview_session_purge(r, "person-a", &result) == DUNLIN_SESSION_PURGE_RECOVERY_REQUIRED);
        assert(dunlin_apply_session_purge(r, "person-b", "different-request", review.token, &result) == DUNLIN_SESSION_PURGE_BUSY);
    }
    assert(dunlin_apply_session_purge(r, "person-a", "confirmed-cleanup", review.token, &result) == DUNLIN_SESSION_PURGE_OK);
    assert(result.checkpoints == 3 && result.temporary_files == 1 && result.unresolved_files == 1);
    assert(!dunlin_close(r));
    r = open_runtime("config.json", "person-a");
    assert(dunlin_apply_session_purge(r, "person-a", "confirmed-cleanup", review.token, &result) ==
           DUNLIN_SESSION_PURGE_ALREADY_COMPLETED);
    assert(result.checkpoints == 3 && result.unresolved_files == 1);
    assert(!events(r, "generation-1") && !events(r, "generation-2"));
    unsigned before = calls;
    ah_result absent = dunlin_turn_for_model(r, NULL, "generation-1", NULL, NULL, NULL);
    assert(absent.status == AH_FAILED && absent.text && strstr(absent.text, "no saved turn") && calls == before);
    free(absent.text);
    char file[100];
    snprintf(file, sizeof file, "sessions/%s.json", beta);
    assert(access(file, F_OK) != 0);
    assert(dunlin_set_session_owner(r, "person-b"));
    retained(r, "generation-1", "PERSON_B_FIRST", "PERSON_A_FIRST_ALPHA");
    retained(c, "generation-1", "PERSON_C_OTHER_STORE", "PERSON_A_FIRST_ALPHA");
    assert(dunlin_set_session_owner(r, NULL));
    retained(r, "legacy", "UNOWNED_LEGACY_MARKER", NULL);
    assert(!dunlin_close(r) && !dunlin_close(c));

    configuration("flat.json", "flat", 0);
    r = open_runtime("flat.json", NULL);
    run(r, "same", "LEGACY_FLAT");
    assert(dunlin_set_session_owner(r, "person-a"));
    forbidden_history = "LEGACY_FLAT";
    run(r, "same", "OWNED_FLAT");
    forbidden_history = NULL;
    retained(r, "same", "OWNED_FLAT", "LEGACY_FLAT");
    assert(dunlin_set_session_owner(r, NULL));
    visible = dunlin_conversations(r);
    assert(visible && json_object_array_length(visible) == 1 &&
           !strcmp(json_object_get_string(json_object_array_get_idx(visible, 0)), "same"));
    json_object_put(visible);
    retained(r, "same", "LEGACY_FLAT", "OWNED_FLAT");
    assert(!dunlin_close(r));
    if (argc == 3) puts("PASS interrupted process resumed the reviewed removal set");
    puts("PASS person ownership, cross-profile/generation cleanup, stale review, busy writer, durable retry, no restore and unrelated/legacy history preservation");
}
