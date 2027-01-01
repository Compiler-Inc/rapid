#import "bridge.h"

TagKey const TagKeyAlpha = @"alpha";
ExtTag const ExtTagBeta = @"beta";

@implementation Container
@end

@implementation BitUser
- (unsigned)readPacked:(PackedBits)p simple:(SimpleBits)s {
    return p.lo + p.hi + s.a + s.b;
}
@end
