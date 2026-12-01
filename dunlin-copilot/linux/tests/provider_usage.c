#include "../settings.c"
#include <stdlib.h>

static gint requests, finished, waiting, missing;

void dc_free(void *ptr) { free(ptr); }

int dc_provider_usage_supported(const char *auth, const char *endpoint)
{
    return !strcmp(auth, "bearer") && !strcmp(endpoint, "https://api.deepseek.com");
}

int dc_linux_vault_load_optional_unlocked(dc_linux_vault *vault, const char *reference,
                                         char **out, GCancellable *cancel)
{
    g_assert_cmpstr(vault->directory, ==, "fixture-identity");
    g_assert_cmpstr(reference, ==, "fixture-ref");
    g_assert_true(G_IS_CANCELLABLE(cancel));
    *out = g_atomic_int_get(&missing) ? NULL : strdup("fake-credential");
    return 1;
}

char *dc_account_model_credential_current(const char *directory, const char *auth,
                                          const char *reference, const dc_model_vault *vault, int *error)
{
    (void)error;
    g_assert_cmpstr(directory, ==, "fixture-identity");
    g_assert_cmpstr(auth, ==, "bearer");
    g_assert_null(vault->save);
    char *out = NULL;
    g_assert_true(vault->load(vault->user, reference, &out));
    return out;
}

char *dc_provider_usage_query(const char *auth, const char *endpoint, const char *credential)
{
    g_assert_true(dc_provider_usage_supported(auth, endpoint));
    g_assert_cmpstr(credential, ==, "fake-credential");
    g_atomic_int_inc(&requests);
    while (g_atomic_int_get(&waiting)) g_usleep(1000);
    g_atomic_int_inc(&finished);
    return strdup("{\"ok\":true,\"data\":{\"balances\":["
                  "{\"kind\":\"available\",\"currency\":\"CNY\",\"amount\":\"-0.05\"}],"
                  "\"windows\":[{\"window\":\"5h\",\"remainingPercent\":0},"
                  "{\"window\":\"7d\",\"remainingPercent\":37.5},"
                  "{\"window\":\"monthCode\",\"remainingPercent\":\"46\"}]}}");
}

#define WAIT_UNTIL(condition) do { \
    gint64 deadline = g_get_monotonic_time() + G_TIME_SPAN_SECOND * 5; \
    while (!(condition) && g_get_monotonic_time() < deadline) { \
        while (g_main_context_iteration(NULL, FALSE)) {} \
        g_usleep(1000); \
    } \
    g_assert_true(condition); \
} while (0)

int main(int argc, char **argv)
{
    gtk_init(&argc, &argv);
    LinuxClient client = {.data_dir = "fixture-identity"};
    Settings settings = {.client = &client};
    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_add(GTK_CONTAINER(window), line);
    gtk_box_pack_start(GTK_BOX(line), inner, TRUE, TRUE, 0);
    Json *row = json_tokener_parse("{\"id\":\"p\",\"authentication\":\"bearer\","
                                   "\"endpoint\":\"https://third-party.invalid\",\"credentialID\":\"fixture-ref\"}");
    add_provider_usage(&settings, line, inner, row);
    g_assert_null(g_object_get_data(G_OBJECT(line), "provider-usage"));
    putstr(row, "endpoint", "https://api.deepseek.com");
    add_provider_usage(&settings, line, inner, row);
    json_object_put(row);
    ProviderUsage *usage = g_object_get_data(G_OBJECT(line), "provider-usage");
    g_assert_nonnull(usage);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 0);
    gtk_widget_show_all(window);
    WAIT_UNTIL(gtk_widget_get_sensitive(usage->button));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(usage->status)), ==,
                    "可用余额 CNY -0.05 · 5 小时剩余 0.0% · 7 天剩余 37.5%");
    g_atomic_int_set(&missing, 1);
    gtk_button_clicked(GTK_BUTTON(usage->button));
    WAIT_UNTIL(gtk_widget_get_sensitive(usage->button));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(usage->status)), ==, "额度暂不可用");
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 1);
    g_atomic_int_set(&missing, 0);
    g_atomic_int_set(&waiting, 1);
    gtk_button_clicked(GTK_BUTTON(usage->button));
    WAIT_UNTIL(g_atomic_int_get(&requests) == 2);
    client.pending_identity = "fixture-next-identity";
    g_atomic_int_set(&waiting, 0);
    WAIT_UNTIL(gtk_widget_get_sensitive(usage->button));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(usage->status)), ==, "额度暂不可用");
    client.pending_identity = NULL;

    g_atomic_int_set(&waiting, 1);
    gtk_button_clicked(GTK_BUTTON(usage->button));
    WAIT_UNTIL(g_atomic_int_get(&requests) == 3);
    g_atomic_int_inc(&usage->references);
    gtk_widget_destroy(window);
    g_assert_null(usage->client);
    g_assert_true(g_cancellable_is_cancelled(usage->cancel));
    g_atomic_int_set(&waiting, 0);
    WAIT_UNTIL(g_atomic_int_get(&usage->references) == 1);
    g_assert_cmpint(g_atomic_int_get(&finished), ==, 3);
    provider_usage_free(usage);
    g_print("PASS GTK provider row maps once, formats reported balance and quota, skips missing credentials, and discards identity-change and removed-row results\n");
    return 0;
}
