#import "bridge.h"
@implementation Box
@synthesize title = _title, count = _count;
- (instancetype)initWithTitle:(NSString *)title {
    if ((self = [super init])) { _title = [title copy]; _count = 1; }
    return self;
}
+ (NSInteger)limit { return 10; }
- (void)add:(NSInteger)n { self.count += n; }
- (NSString *)extraFor:(NSInteger)n { return [NSString stringWithFormat:@"%@#%ld", self.title, (long)n]; }
- (NSInteger)twice { [self add:self.count]; return self.count; }
@end
@implementation Plain
- (id)copyWithZone:(NSZone *)zone { Plain *p = [Plain new]; p.seen = self.seen + 1; return p; }
@end
@implementation Pair
- (instancetype)initWithFirst:(id)first rest:(NSArray *)rest {
    if ((self = [super init])) { _first = first; _rest = rest; }
    return self;
}
@end
NSInteger totalOf(NSArray<id<Counted>> *all) {
    NSInteger n = 0;
    for (id<Counted> c in all) n += c.count;
    return n;
}
