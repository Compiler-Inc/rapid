#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@interface BatchBox : NSObject
- (void)performUpdates:(void (NS_NOESCAPE ^ _Nullable)(void))updates
            completion:(void (^ _Nullable)(BOOL finished))completion;
@end

void runNoEscapeOptionalBlock(void (NS_NOESCAPE ^ _Nullable block)(void));
NS_ASSUME_NONNULL_END
