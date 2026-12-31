/* 发行构建只从内存校验签名的描述文件。不能让解码工具尝试把证书导入默认钥匙串。 */
#include <Security/CMSDecoder.h>
#include <Security/Security.h>
#include <stdio.h>

static int apple_profile_chain(SecTrustRef trust) {
    CFArrayRef roots = NULL, chain = NULL;
    CFStringRef name = NULL, issuer = NULL;
    int valid = 0;
    if (SecTrustCopyAnchorCertificates(&roots) || !roots ||
        SecTrustSetAnchorCertificates(trust, roots) ||
        SecTrustSetAnchorCertificatesOnly(trust, true) ||
        SecTrustSetNetworkFetchAllowed(trust, false) ||
        !SecTrustEvaluateWithError(trust, NULL)) goto done;
    chain = SecTrustCopyCertificateChain(trust);
    if (!chain || CFArrayGetCount(chain) < 2) goto done;
    SecCertificateRef signer = (SecCertificateRef)CFArrayGetValueAtIndex(chain, 0);
    SecCertificateRef root = (SecCertificateRef)CFArrayGetValueAtIndex(chain, CFArrayGetCount(chain) - 1);
    if (!SecCertificateCopyCommonName(signer, &name) && name &&
        !SecCertificateCopyCommonName(root, &issuer) && issuer &&
        CFEqual(name, CFSTR("Mac OS X Provisioning Profile Signing")) &&
        CFStringHasPrefix(issuer, CFSTR("Apple Root CA"))) valid = 1;
done:
    if (issuer) CFRelease(issuer);
    if (name) CFRelease(name);
    if (chain) CFRelease(chain);
    if (roots) CFRelease(roots);
    return valid;
}

int main(void) {
    static unsigned char input[2 * 1024 * 1024 + 1];
    size_t size = fread(input, 1, sizeof input, stdin), count = 0;
    if (ferror(stdin) || !size || size == sizeof input) return 1;
    CMSDecoderRef decoder = NULL;
    CMSSignerStatus status = kCMSSignerUnsigned;
    SecTrustRef trust = NULL;
    SecPolicyRef policy = SecPolicyCreateBasicX509();
    CFDataRef content = NULL;
    int code = 1;
    if (!policy || CMSDecoderCreate(&decoder) ||
        CMSDecoderUpdateMessage(decoder, input, size) ||
        CMSDecoderFinalizeMessage(decoder) ||
        CMSDecoderGetNumSigners(decoder, &count) || count != 1 ||
        CMSDecoderCopySignerStatus(decoder, 0, policy, false, &status, &trust, NULL) ||
        status != kCMSSignerValid || !trust || !apple_profile_chain(trust) ||
        CMSDecoderCopyContent(decoder, &content) || !content) goto done;
    size_t length = (size_t)CFDataGetLength(content);
    if (length && fwrite(CFDataGetBytePtr(content), 1, length, stdout) == length && !fflush(stdout)) code = 0;
done:
    if (content) CFRelease(content);
    if (trust) CFRelease(trust);
    if (policy) CFRelease(policy);
    if (decoder) CFRelease(decoder);
    return code;
}
