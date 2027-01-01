#import "bridge.h"
@implementation BatchBox
- (void)performUpdates:(void (NS_NOESCAPE ^ _Nullable)(void))updates
            completion:(void (^ _Nullable)(BOOL finished))completion {
    if (updates) updates();
    if (completion) completion(YES);
}
@end

void runNoEscapeOptionalBlock(void (NS_NOESCAPE ^ _Nullable block)(void)) {
    if (block) block();
}
