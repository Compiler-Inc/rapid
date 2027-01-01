#import "bridge.h"
static NSInteger made;
@implementation Animal { NSMutableDictionary *_all; }
+ (NSInteger)made { return made; }
- (instancetype)initWithName:(NSString *)name { return [self initWithName:name legs:4]; }
- (instancetype)initWithName:(NSString *)name legs:(NSInteger)legs {
    if ((self = [super init])) { _name = [name copy]; _legs = legs; _all = [NSMutableDictionary new]; made++; }
    return self;
}
+ (Animal *)animalNamed:(NSString *)name { return name.length ? [[Animal alloc] initWithName:name] : nil; }
+ (instancetype)animalWithLegs:(NSInteger)legs { return [[self alloc] initWithName:@"some" legs:legs]; }
- (double)weight { return _legs * 2.5; }
- (NSDictionary *)scores { return [_all copy]; }
- (void)setScores:(NSDictionary *)scores { _all = [scores mutableCopy]; }
- (NSString *)describeWithPrefix:(NSString *)prefix { return [NSString stringWithFormat:@"%@%@/%ld", prefix, _name, (long)_legs]; }
- (void)addScore:(double)score forKey:(NSString *)key { _all[key] = @(score); }
- (NSInteger)sumOf:(NSArray<NSNumber *> *)numbers { NSInteger s = 0; for (NSNumber *n in numbers) s += n.integerValue; return s; }
- (id)anythingAtIndex:(NSUInteger)index { return index ? @"text" : @(7); }
- (CGRect)frameInsideRect:(CGRect)rect { return CGRectInset(rect, 1, 2); }
@end
@implementation Dog
- (instancetype)initWithName:(NSString *)name legs:(NSInteger)legs { return [super initWithName:[name uppercaseString] legs:legs]; }
- (NSString *)describeWithPrefix:(NSString *)prefix { return [[super describeWithPrefix:prefix] stringByAppendingString:@"!"]; }
- (void)bark { self.tame = !self.tame; }
@end
