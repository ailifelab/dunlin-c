#import "workspace_guest_session.h"

#include <errno.h>
#include <time.h>

@interface DunlinWorkspaceGuestSession () <VZVirtualMachineDelegate>
@end

@implementation DunlinWorkspaceGuestSession {
    dispatch_queue_t _queue;
    VZVirtualMachine *_guest;
    DunlinWorkspaceGuestSession *_runningSession;
    void (^_stopped)(NSError *);
    dispatch_source_t _timer;
    uint64_t _deadline;
    int _stopReason;
    BOOL _started;
    BOOL _starting;
    BOOL _stopping;
}

- (instancetype)initWithConfiguration:(VZVirtualMachineConfiguration *)configuration
    error:(NSError **)error
{
    self = [super init];
    if (!self || ![configuration validateWithError:error]) return nil;
    _queue = dispatch_queue_create("dunlin.workspace-guest", DISPATCH_QUEUE_SERIAL);
    _guest = [[VZVirtualMachine alloc] initWithConfiguration:configuration queue:_queue];
    return self;
}

- (void)recordExpiry {
    if (!_stopReason && _deadline && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) >= _deadline)
        _stopReason = ETIMEDOUT;
}

- (void)finish:(NSError *)error {
    if (!_stopped) return;
    [self recordExpiry];
    if (_stopReason)
        error = [NSError errorWithDomain:NSPOSIXErrorDomain code:_stopReason userInfo:nil];
    if (_timer) dispatch_source_cancel(_timer);
    _timer = nil;
    void (^callback)(NSError *) = _stopped;
    _stopped = nil;
    _guest.delegate = nil;
    _runningSession = nil;
    callback(error);
}

- (void)startWithTimeoutMilliseconds:(uint32_t)timeout
                        bootHandler:(void (^)(void))booted
                     stoppedHandler:(void (^)(NSError *))stopped
{
    dispatch_async(_queue, ^{
        if (self->_started) {
            stopped([NSError errorWithDomain:NSPOSIXErrorDomain code:EALREADY userInfo:nil]);
            return;
        }
        if (!timeout) {
            stopped([NSError errorWithDomain:NSPOSIXErrorDomain code:EINVAL userInfo:nil]);
            return;
        }
        self->_started = YES;
        self->_stopped = stopped;
        if (self->_stopReason) {
            [self finish:nil];
            return;
        }
        self->_runningSession = self;
        self->_guest.delegate = self;
        uint64_t budget = (uint64_t)timeout * NSEC_PER_MSEC;
        self->_deadline = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + budget;
        self->_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, self->_queue);
        if (!self->_timer) {
            [self finish:[NSError errorWithDomain:NSPOSIXErrorDomain code:ENOMEM userInfo:nil]];
            return;
        }
        dispatch_source_set_timer(self->_timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)budget),
                                  DISPATCH_TIME_FOREVER, 0);
        dispatch_source_set_event_handler(self->_timer, ^{
            if (!self->_stopped) return;
            if (!self->_stopReason) self->_stopReason = ETIMEDOUT;
            [self stopIfRunning];
        });
        dispatch_activate(self->_timer);
        self->_starting = YES;
        [self->_guest startWithCompletionHandler:^(NSError *error) {
            self->_starting = NO;
            [self recordExpiry];
            if (error) [self finish:error];
            else if (self->_stopReason) [self stopIfRunning];
            else if (self->_stopped) booted();
        }];
    });
}

- (void)stopIfRunning {
    if (!_stopped || _starting || _stopping) return;
    if (!_guest.canStop) {
        VZVirtualMachineState state = _guest.state;
        if (state == VZVirtualMachineStateStopped || state == VZVirtualMachineStateError) {
            [self finish:nil];
        } else {
            _stopping = YES;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), _queue, ^{
                self->_stopping = NO;
                [self stopIfRunning];
            });
        }
        return;
    }
    _stopping = YES;
    [_guest stopWithCompletionHandler:^(NSError *error) {
        self->_stopping = NO;
        VZVirtualMachineState state = self->_guest.state;
        if (!error || state == VZVirtualMachineStateStopped || state == VZVirtualMachineStateError)
            [self finish:error];
        else
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), self->_queue, ^{
                [self stopIfRunning];
            });
    }];
}

- (void)connectToGuestPort:(uint32_t)port
               completion:(void (^)(VZVirtioSocketConnection *, NSError *))completion
{
    dispatch_async(_queue, ^{
        [self recordExpiry];
        int error = self->_stopReason;
        if (!error && (!self->_stopped || self->_guest.state != VZVirtualMachineStateRunning))
            error = ENOTCONN;
        VZSocketDevice *device = error ? nil : self->_guest.socketDevices.firstObject;
        if (!error && (![device isKindOfClass:VZVirtioSocketDevice.class] ||
                       self->_guest.socketDevices.count != 1)) error = ENOTSUP;
        if (error) {
            completion(nil, [NSError errorWithDomain:NSPOSIXErrorDomain code:error userInfo:nil]);
            return;
        }
        [(VZVirtioSocketDevice *)device connectToPort:port completionHandler:^(
            VZVirtioSocketConnection *connection, NSError *failure) {
            [self recordExpiry];
            if (self->_stopReason || !self->_stopped) {
                int reason = self->_stopReason ?: ENOTCONN;
                completion(nil, [NSError errorWithDomain:NSPOSIXErrorDomain code:reason userInfo:nil]);
            } else {
                completion(connection, failure);
            }
        }];
    });
}

- (void)cancel {
    dispatch_async(_queue, ^{
        [self recordExpiry];
        if (!self->_stopReason) self->_stopReason = ECANCELED;
        [self stopIfRunning];
    });
}

- (void)guestDidStopVirtualMachine:(VZVirtualMachine *)guest {
    if (guest == _guest) [self finish:nil];
}

- (void)virtualMachine:(VZVirtualMachine *)guest didStopWithError:(NSError *)error {
    if (guest == _guest) [self finish:error];
}
@end
