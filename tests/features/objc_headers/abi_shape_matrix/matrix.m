#import "bridge.h"

static NSError *makeErr(NSInteger code) {
    return [NSError errorWithDomain:@"AbiMatrix" code:code userInfo:nil];
}

@implementation AbiMatrix

- (void)voidFalse:(NSInteger)mode completion:(void (^)(BOOL, NSError *))completion {
    if (mode == 0) completion(YES, nil);
    else if (mode == 1) completion(NO, nil);
    else completion(NO, makeErr(11));
}

- (void)voidTrue:(NSInteger)mode completion:(void (^)(BOOL, NSError *))completion {
    if (mode == 0) completion(NO, nil);
    else if (mode == 1) completion(YES, nil);
    else completion(YES, makeErr(12));
}

- (void)countFalse:(NSInteger)mode completion:(void (^)(BOOL, NSUInteger, NSError *))completion {
    if (mode == 0) completion(YES, 42, nil);
    else if (mode == 1) completion(NO, 99999, nil); /* poison count! */
    else completion(NO, 88888, makeErr(13));
}

- (void)countFlagSecond:(NSInteger)mode completion:(void (^)(NSUInteger, BOOL, NSError *))completion {
    if (mode == 0) completion(77, YES, nil);
    else if (mode == 1) completion(77777, NO, nil); /* poison count! */
    else completion(66666, NO, makeErr(14));
}

- (void)valueTrue:(NSInteger)mode completion:(void (^)(BOOL, NSInteger, NSError *))completion {
    if (mode == 0) completion(NO, -17, nil);
    else if (mode == 1) completion(YES, 55555, nil); /* poison value! */
    else completion(YES, 44444, makeErr(15));
}

- (void)pairFalse:(NSInteger)mode completion:(void (^)(BOOL, NSString *, NSInteger, NSError *))completion {
    if (mode == 0) completion(YES, @"ok", 7, nil);
    else if (mode == 1) completion(NO, @"POISON", 33333, nil);
    else completion(NO, nil, 22222, makeErr(16));
}

- (void)argZeroIgnored:(NSInteger)mode completion:(void (^)(BOOL, NSError *))completion {
    if (mode == 0) completion(YES, nil);
    else if (mode == 1) completion(NO, nil);
    else completion(NO, makeErr(17));
}

- (void)errFirst:(NSInteger)mode completion:(void (^)(NSError *, NSString *))completion {
    if (mode == 0) completion(nil, @"first");
    else completion(makeErr(18), @"POISON");
}

- (void)errFirstFlagSecond:(NSInteger)mode completion:(void (^)(NSError *, BOOL, NSUInteger))completion {
    if (mode == 0) completion(nil, YES, 123);
    else if (mode == 1) completion(nil, NO, 999); /* poison count! */
    else completion(makeErr(19), NO, 888);
}

- (NSUInteger)errZeroUInt:(NSInteger)mode error:(NSError **)error {
    if (mode == 0) return 55;
    if (error) *error = makeErr(20);
    return 0;
}

- (BOOL)errZeroBool:(NSInteger)mode error:(NSError **)error {
    if (mode == 0) return YES;
    if (error) *error = makeErr(21);
    return NO;
}

- (BOOL)errNonzeroBool:(NSInteger)mode error:(NSError **)error {
    if (mode == 0) return NO;
    if (error) *error = makeErr(22);
    return YES;
}

- (NSInteger)errNonzeroInt:(NSInteger)mode error:(NSError **)error {
    if (mode == 0) return 0;
    if (error) *error = makeErr(23);
    return 3;
}

- (NSUInteger)errNonnullUInt:(NSInteger)mode error:(NSError **)error {
    if (mode == 0) return 0;       /* 0 is valid when *error == nil! */
    if (mode == 1) return 64;
    if (error) *error = makeErr(24);
    return 999;                    /* poison return value! */
}

- (ShapeStatus)errNonnullEnum:(NSInteger)mode error:(NSError **)error {
    if (mode == 0) return ShapeStatusPending;
    if (error) *error = makeErr(25);
    return ShapeStatusFailed;
}

- (BOOL)innerError:(NSInteger)mode error:(NSError **)error usingBlock:(void (NS_NOESCAPE ^)(NSInteger))block {
    if (mode == 0) { block(31); return YES; }
    if (error) *error = makeErr(26);
    return NO;
}

- (NSString *)errNullObj:(NSInteger)mode error:(NSError **)error {
    if (mode == 0) return @"dict";
    if (error) *error = makeErr(27);
    return nil;
}

@end
