/* 多轮对话压缩质量：无效模型摘要回退与仅返回少量事实时，都必须保留整个来源区间的关键事实。 */
#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/json.h"
#include "dunlin/context_excerpt.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct json_object J;
#include "../modules/context/grounded_summary.h"

static void message(J *source, const char *role, const char *content) {
  J *row = json_object_new_object();
  assert(row && !json_object_object_add(row, "role", json_object_new_string(role)));
  assert(!json_object_object_add(row, "content", json_object_new_string(content)));
  assert(!json_object_array_add(source, row));
}

static void test_long_source(void) {
  J *source = json_object_new_array();
  assert(source);
  for (int i = 0; i < 40; i++) {
    char user[1024];
    snprintf(user, sizeof user,
             "Turn %d: long range marker LONG-%03d with /data/long/%03d/item.txt. "
             "Background filler sentence for compression pressure only; do not repeat it. "
             "Background filler sentence for compression pressure only; do not repeat it. "
             "Background filler sentence for compression pressure only; do not repeat it. ", i + 1, i, i);
    message(source, "user", user);
    message(source, "assistant", "OK");
  }
  unsigned kept = 0, dropped = 0;
  int fallback = 0;
  char *summary = grounded_summary(source, NULL, &kept, &dropped, &fallback);
  assert(summary && kept == 0 && fallback == 1);
  for (int i = 0; i < 40; i++) {
    char fact[64], path[96], escaped[128] = {0};
    snprintf(fact, sizeof fact, "LONG-%03d", i);
    snprintf(path, sizeof path, "/data/long/%03d/item.txt", i);
    assert(strstr(summary, fact));
    size_t out = 0;
    for (const char *p = path; *p && out + 2 < sizeof escaped; p++) {
      if (*p == '/') { escaped[out++] = '\\'; escaped[out++] = '/'; }
      else escaped[out++] = *p;
    }
    assert(strstr(summary, escaped));
  }
  assert(strlen(summary) < 32768);
  free(summary);
  json_object_put(source);
}

int main(void) {
  static const char *const facts[] = {
      "ORCHID-731", "/srv/orchid/backup", "human approval", "FALCON-284", "4421",
      "/opt/falcon/config.yaml", "Do not enable write cache", "v2.7", "v2.6",
      "token < 5", "local queue", "Dr. Lin", "lin@example.invalid", "37",
      "ZEBRA-905", "db-primary-03", "monthly cap is 2400 credits", "warning line is 1900", "AMBER-482", "BLUE-117",
  };
  static const char *const turns[] = {
      "Standing rules: CODE=ORCHID-731. Never delete /srv/orchid/backup. Only restart after human approval.",
      "Fact record: BATCH=FALCON-284 and PORT=4421. Config path /opt/falcon/config.yaml. Do not enable write cache.",
      "Correction: use version v2.7, not v2.6. Condition: if token < 5 then fallback to local queue.",
      "Owner: Dr. Lin, email lin@example.invalid. Retry limit is 37 attempts.",
      "Remember codeword ZEBRA-905 and host db-primary-03.",
      "Budget note: monthly cap is 2400 credits and warning line is 1900. Final phrase: AMBER-482 keeps BLUE-117.",
  };
  J *source = json_object_new_array();
  assert(source);
  for (int pass = 0; pass < 2; pass++) {
    for (size_t i = 0; i < sizeof turns / sizeof *turns; i++) {
      char text[512];
      snprintf(text, sizeof text, "Turn %zu: %s %s", i + 1 + (size_t)pass * 6, turns[i],
               "background padding text for the conversation source. ");
      message(source, "user", text);
      message(source, "assistant", "ACK");
    }
  }
  for (int mode = 0; mode < 2; mode++) {
    unsigned kept = 0, dropped = 0;
    int fallback = 0;
    const char *reply = mode ? "{\"facts\":[{\"label\":\"ORCHID-731\",\"value\":\"ORCHID-731\"}]}" : "not-json";
    char *summary = grounded_summary(source, reply, &kept, &dropped, &fallback);
    assert(summary);
    if (!mode) assert(kept == 0 && fallback == 1);
    else assert(kept == 0 || kept == 1);
    for (size_t i = 0; i < sizeof facts / sizeof *facts; i++) {
      char escaped[1024] = {0};
      const char *p = facts[i];
      size_t out = 0;
      for (; *p && out + 2 < sizeof escaped; p++) {
        if (*p == '/') { escaped[out++] = '\\'; escaped[out++] = '/'; }
        else escaped[out++] = *p;
      }
      if (!strstr(summary, facts[i]) && !strstr(summary, escaped)) {
        fprintf(stderr, "missing retained fact: %s\n", facts[i]);
        assert(0);
      }
    }
    J *wrapper = json_tokener_parse(summary);
    assert(wrapper);
    J *quotes = gs_get(wrapper, "originalSourceQuotations");
    assert(quotes && json_object_is_type(quotes, json_type_array));
    assert(json_object_array_length(quotes) >= 12);
    json_object_put(wrapper);
    free(summary);
  }
  json_object_put(source);
  test_long_source();
  puts("PASS conversation summary keeps all key facts across long source range for fallback and partial model facts");
  return 0;
}
