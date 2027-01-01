#import "bridge.h"
NSString *const PlainKey = @"plain";
static NSInteger made;
@implementation Stack { NSMutableArray *_a; }
+ (NSInteger)made { return made; }
- (instancetype)init { if ((self = [super init])) { _a = [NSMutableArray new]; made++; } return self; }
- (void)push:(id)item { [_a addObject:item]; }
- (id)pop { id x = _a.lastObject; if (x) [_a removeLastObject]; return x; }
- (NSArray *)items { return [_a copy]; }
@end
@implementation NSString (Extra)
- (NSInteger)vowels { return [[self componentsSeparatedByCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"aeiou"]] count] - 1; }
- (NSString *)twice { return [self stringByAppendingString:self]; }
@end
@implementation XEngine
- (NSInteger)power { return 5; }
- (void)startWithSpeed:(double)speed options:(NSStringCompareOptions)options { _speed = speed + options; }
@end
@implementation XEngine (More)
- (NSInteger)gearForSpeed:(double)speed { return (NSInteger)speed / 10; }
+ (NSString *)kind { return @"engine"; }
@end
