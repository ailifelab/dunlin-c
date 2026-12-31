#ifndef DUNLIN_MACOS_WORKER_GUEST_LAYOUT_H
#define DUNLIN_MACOS_WORKER_GUEST_LAYOUT_H

#include <CommonCrypto/CommonDigest.h>

/* 构建封存与宿主并行解压必须使用同一份连续 gzip 布局。
 * 长度和摘要仅对应 scripts/worker-guest/bundled-assets.sha256 中的基础镜像。 */
enum {
    script_first = 71230112,
    script_second = 18596643,
    script_third = 7459,
    script_third_offset = script_first + script_second,
    script_packed = script_third_offset + script_third
};

static const unsigned char script_image_digest[CC_SHA256_DIGEST_LENGTH] = {
    0xa3,0xa9,0xc2,0xb0,0x14,0xe4,0x46,0x7c,0x88,0x33,0x29,0xba,0xae,0x2b,0xe4,0xe2,
    0x21,0xc6,0xef,0x79,0x98,0x89,0xfa,0x23,0x11,0x0f,0xd5,0x74,0x84,0xf3,0x68,0x35
};

#endif
