#import "bridge.h"

@implementation Vehicle
- (instancetype)initWithName:(NSString *)name wheels:(NSInteger)wheels {
    if ((self = [super init])) {
        _name = [name copy];
        _wheels = wheels;
    }
    return self;
}
- (instancetype)init {
    return [self initWithName:@"base" wheels:2];
}
- (NSString *)summary {
    return [NSString stringWithFormat:@"%@(%ld)", _name, (long)_wheels];
}
+ (NSString *)category {
    return @"Vehicle";
}
@end
