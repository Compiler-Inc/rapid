#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@interface Relay<T> : NSObject
- (NSInteger)pass:(T)item to:(NSInteger (^)(T _Nullable))action;
- (T _Nullable (^)(T _Nullable))echo;
@end
NS_ASSUME_NONNULL_END
