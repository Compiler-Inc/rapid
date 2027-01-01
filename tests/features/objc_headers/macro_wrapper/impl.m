#import "bridge.h"

@implementation K_TYPE(Box) { NSInteger _value; }
- (instancetype)initWithValue:(NSInteger)value {
    self = [super init];
    if (self) _value = value;
    return self;
}
- (NSInteger)value { return _value; }
- (NSInteger)doubleValue { return _value * 2; }
@end

@implementation K_TYPE(Session) { NSInteger _total; }
- (instancetype)initWithStart:(NSInteger)start {
    self = [super init];
    if (self) _total = start;
    return self;
}
- (NSInteger)total { return _total; }
- (NSInteger)onStep:(NSInteger)n { _total += n; return _total; }
- (NSInteger)tag { return 42; }
- (NSInteger)ping:(NSInteger)x { return x + 100; }
@end

@implementation K_TYPE(Session) (Extra)
- (NSInteger)bonus:(NSInteger)x { return [self total] + x; }
@end

@implementation K_TYPE(ForwardHost)
- (NSInteger)notify:(NSInteger)x {
    return self.receiver ? [self.receiver receive:x] : -1;
}
@end
