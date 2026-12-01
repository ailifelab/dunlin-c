#ifndef DUNLIN_MACOS_WORKSPACE_GUEST_H
#define DUNLIN_MACOS_WORKSPACE_GUEST_H

#import <Virtualization/Virtualization.h>

NS_ASSUME_NONNULL_BEGIN

/* Apply the workspace transport boundary with the explicit dunlin-job mount
 * tag to an unstarted configuration. The canonical input and output
 * directories must be disjoint. Output is owned by
 * the host euid and private. The caller keeps both roots stable until stop.
 * No network or socket devices are configured. Failure leaves config intact. */
BOOL DunlinConfigureWorkspaceGuestShares(VZVirtualMachineConfiguration *configuration,
    NSURL *input, NSURL *output, NSError * _Nullable * _Nullable error);

/* Construct a headless, disk-booted macOS job using public Virtualization
 * APIs and an explicit task share for a root-private guest mount. The caller provisions private
 * task copies named disk.img and auxiliary.img in state and supplies the
 * installed guest's hardware model and machine identifier. State, input and
 * output must be disjoint.
 * Returns a validated configuration or nil with an error. The caller owns
 * lifecycle, exclusive use of the installed identity and cleanup. */
VZVirtualMachineConfiguration * _Nullable DunlinCreateWorkspaceGuest(
    NSURL *state, NSURL *input, NSURL *output, VZMacHardwareModel *model,
    VZMacMachineIdentifier *machine, NSUInteger cpus, uint64_t memory,
    NSError * _Nullable * _Nullable error);

/* Configure an offline first-boot console on a dedicated installation.
 * Caller exclusively leases state and keeps its images stable until stop.
 * Optional media is a private canonical directory disjoint from state, kept
 * stable until stop and exposed read-only. Nil media means no host shares.
 * The returned configuration has a display and input devices, no networking,
 * and does not start the guest. Errors return nil. */
VZVirtualMachineConfiguration * _Nullable DunlinCreateWorkspaceProvisioningGuest(
    NSURL *state, NSURL * _Nullable media, VZMacHardwareModel *model, VZMacMachineIdentifier *machine,
    NSUInteger cpus, uint64_t memory, NSError * _Nullable * _Nullable error);

NS_ASSUME_NONNULL_END
#endif
