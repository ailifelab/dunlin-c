#ifndef DUNLIN_PORTAL_CAPTURE_LINUX_H
#define DUNLIN_PORTAL_CAPTURE_LINUX_H
#ifdef __cplusplus
extern "C" {
#endif
/* Optional Linux host component. Compile portal.inc once with GIO >=2.50;
 * no GTK, filesystem, application state, shell or kernel/SDK dependency.
 * All API calls and callbacks use the initiating GLib main context/thread.
 * Caller owns the returned handle. Callback runs at most once; URI is borrowed
 * only during callback and ownership of the portal's file is NOT transferred.
 * cancel closes the portal and completes locally even if Close has no Response.
 * free detaches callback, cancels and releases caller ownership; late replies
 * cannot access the former user pointer. Parent may be empty per portal spec. */
typedef struct dc_portal_capture dc_portal_capture;
typedef enum {DC_PORTAL_CAPTURE_OK,DC_PORTAL_CAPTURE_CANCELLED,DC_PORTAL_CAPTURE_FAILED,DC_PORTAL_CAPTURE_TIMEOUT} dc_portal_capture_status;
typedef void (*dc_portal_capture_done)(void *,dc_portal_capture_status,const char *uri);
/* Options are copied before returning. interactive must be 0 or 1; zero asks
 * the desktop for its noninteractive screenshot (normally the complete screen).
 * The desktop retains control of consent and the returned image. Never switch
 * modes automatically after a cancelled/failed user-selected request. */
typedef struct {unsigned timeout_ms;int interactive;} dc_portal_capture_options;
dc_portal_capture *dc_portal_capture_begin_with_options(const char *parent_window,const dc_portal_capture_options *,dc_portal_capture_done,void *user);
/* Compatibility/default entry point: requests interactive capture. */
dc_portal_capture *dc_portal_capture_begin(const char *parent_window,unsigned timeout_ms,dc_portal_capture_done,void *user);
void dc_portal_capture_cancel(dc_portal_capture *);
void dc_portal_capture_free(dc_portal_capture *);
#ifdef __cplusplus
}
#endif
#endif
