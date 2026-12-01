#ifndef DUNLIN_DESKTOP_PROJECT_IMAGE_H
#define DUNLIN_DESKTOP_PROJECT_IMAGE_H
#include "dunlin/image_resource.h"

typedef enum { DC_IMAGE_UNKNOWN, DC_IMAGE_PNG, DC_IMAGE_JPEG, DC_IMAGE_WEBP, DC_IMAGE_GIF } dc_image_format;

typedef struct {
    dl_image_info info;
    const char *mime;
    int normalized;
} dc_project_image_source;

dc_image_format dc_image_declared_format(const char *basename);
dc_image_format dc_image_signature(const unsigned char *,size_t);
dc_image_format dc_image_media_format(const char *mime);
/* On success, bytes are either retained or replaced by malloc-owned bounded
 * PNG bytes and source describes the original. Failure keeps input owned by
 * the caller. Uses a native decoder solely with a preflighted raster. */
dl_image_status dc_project_image_prepare(dc_image_format,unsigned char **bytes,size_t *size,
                                         dc_project_image_source *source);
#endif
