#ifndef GUI_NATIVE_CATALOG_PROBE_H
#define GUI_NATIVE_CATALOG_PROBE_H
/* 只观察宿主和本地服务之间的调用，不打开套接字、数据库或钥匙串。 */
typedef struct {
    int fail, queue, cancel, published, invalidated, ready, takes, binds, finishes, cancelled, last_mcp;
} GuiCatalogProbe;
extern GuiCatalogProbe probe;
const char *probe_wire(void);
#endif
