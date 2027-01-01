#import "bridge.h"
@implementation Player { NSInteger _n; }
- (NSInteger)count { return _n; }
- (void)add:(NSInteger)n { _n += n; }
- (NSString *)play:(NSInteger)steps {
    for (NSInteger i = 1; i <= steps; i++) {
        _n++;
        [self.delegate player:self didReach:i];
        if ([self.delegate playerShouldStop:self]) break;
    }
    return [self.delegate respondsToSelector:@selector(titleForPlayer:)] ? [self.delegate titleForPlayer:self] : @"untitled";
}
- (NSInteger)total:(NSArray<id<Counting>> *)all { NSInteger s = 0; for (id<Counting> c in all) { [c add:1]; s += c.count; } return s; }
@end
NSInteger limitOf(id<PlayerDelegate> d) { return [d respondsToSelector:@selector(limit)] ? d.limit : -1; }
