#ifndef DUNLIN_MACOS_WORKSPACE_GUEST_SESSION_H
#define DUNLIN_MACOS_WORKSPACE_GUEST_SESSION_H

#import <Virtualization/Virtualization.h>
#include <stdint.h>

NS_ASSUME_NONNULL_BEGIN

/* One-shot VM lifecycle. Start and cancel may be requested from any thread.
 * The accepted start's callbacks run on the session's serial queue. A
 * repeated start reports EALREADY to its own callback on that queue.
 * The session retains the VM until it stops. The caller owns the job lease
 * and must keep the directories pinned until the accepted start settles.
 * A zero timeout reports EINVAL and leaves the session available to start.
 * A nonzero timeout covers boot and execution on the host's monotonic clock.
 * Cancellation and expiry stop the whole VM. The accepted start settles with
 * ECANCELED or ETIMEDOUT after stop, or before boot if it never starts.
 * A nil error confirms a normal guest shutdown, not command success.
 * A cancelled or errored job must never publish output. */
@interface DunlinWorkspaceGuestSession : NSObject
- (instancetype)init NS_UNAVAILABLE;
- (nullable instancetype)initWithConfiguration:(VZVirtualMachineConfiguration *)configuration
    error:(NSError * _Nullable * _Nullable)error NS_DESIGNATED_INITIALIZER;
- (void)startWithTimeoutMilliseconds:(uint32_t)timeout
                        bootHandler:(void (^)(void))booted
                     stoppedHandler:(void (^)(NSError * _Nullable))stopped;
/* Call after boot. Completion runs on the VM queue. Retain the returned
 * connection for as long as its file descriptor is in use. A missing device,
 * cancelled session, or connection refused by the guest returns an error. */
- (void)connectToGuestPort:(uint32_t)port
               completion:(void (^)(VZVirtioSocketConnection * _Nullable,
                                     NSError * _Nullable))completion;
- (void)cancel;
@end

NS_ASSUME_NONNULL_END
#endif
