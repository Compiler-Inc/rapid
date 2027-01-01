#import "bridge.h"

NSErrorDomain const kTaskErrorDomain = @"org.example.task";

@implementation TaskRunner
- (BOOL)runMode:(NSInteger)mode error:(NSError **)error {
    if (mode == 0) {
        return YES;
    }
    NSInteger code = kTaskErrorCodeUnknown;
    if (mode == 1) {
        code = kTaskErrorCodeCanceled;
    } else if (mode == 2) {
        code = kTaskErrorCodeTimeout;
    }
    if (error) {
        *error = [NSError errorWithDomain:kTaskErrorDomain code:code userInfo:nil];
    }
    return NO;
}
@end
