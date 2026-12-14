#ifndef DC_MACOS_DISCOVERY_PROBES_H
#define DC_MACOS_DISCOVERY_PROBES_H
#ifdef __APPLE__
#include <stddef.h>
typedef struct {
 const char *id,*program;const char *const *argv;const char *parser;
 unsigned timeout_ms;int broker;
} dc_discovery_probe;
/* Immutable closed table. No tool/model argv accepted for a probe. */
const dc_discovery_probe *dc_discovery_probe_find(const char *);
const dc_discovery_probe *dc_discovery_probe_table(size_t *);
#endif
#endif
