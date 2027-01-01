#import "bridge.h"
@implementation Relay
- (NSInteger)pass:(id)item to:(NSInteger (^)(id))action {
    return action(item) + action(nil);
}
- (id (^)(id))echo { return ^id(id value) { return value; }; }
@end
