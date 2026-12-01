#ifndef DUNLIN_WORKSPACE_GUEST_INSTALL_H
#define DUNLIN_WORKSPACE_GUEST_INSTALL_H

#import <Virtualization/Virtualization.h>

NS_ASSUME_NONNULL_BEGIN

/* Prepare a new installation from local Apple media. The caller owns an
 * empty canonical directory (0700, no extended ACL), controls its lifetime
 * and keeps the media stable through installation. This creates sparse
 * disk.img, auxiliary.img, hardware-model and machine-identifier.
 * The returned machine has no host shares, guest network or socket devices.
 * No guest is started. On success, stateLease receives an owned descriptor
 * with an exclusive lock. Keep it open until installation and the completion
 * marker are settled, then close it. On failure, stateLease receives -1.
 * Remove this disposable state if installation fails. */
VZVirtualMachineConfiguration * _Nullable DunlinPrepareWorkspaceGuestInstall(
    NSURL *state, VZMacOSRestoreImage *image, uint64_t diskBytes,
    int *stateLease, NSError * _Nullable * _Nullable error);

NS_ASSUME_NONNULL_END
#endif
