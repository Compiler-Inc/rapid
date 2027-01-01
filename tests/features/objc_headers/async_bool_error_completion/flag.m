#import "bridge.h"
@implementation AsyncBoolFlag
- (void)checkFalse:(BOOL)succeed withNilError:(BOOL)nilErr completion:(void (^)(BOOL, NSError * _Nullable))completion {
    if (succeed) completion(YES, nil);
    else if (nilErr) completion(NO, nil);
    else completion(NO, [NSError errorWithDomain:@"flag" code:17 userInfo:nil]);
}
- (void)checkTrue:(BOOL)fail withNilError:(BOOL)nilErr completion:(void (^)(BOOL, NSError * _Nullable))completion {
    if (!fail) completion(NO, nil);
    else if (nilErr) completion(YES, nil);
    else completion(YES, [NSError errorWithDomain:@"flag" code:23 userInfo:nil]);
}
- (void)checkZeroIndex:(BOOL)succeed completion:(void (^)(BOOL, NSError * _Nullable))completion {
    if (succeed) completion(YES, nil);
    else completion(NO, [NSError errorWithDomain:@"flag" code:31 userInfo:nil]);
}
@end
