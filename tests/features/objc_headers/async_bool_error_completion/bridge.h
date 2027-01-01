#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@interface AsyncBoolFlag : NSObject
- (void)checkFalse:(BOOL)succeed withNilError:(BOOL)nilErr completion:(void (^)(BOOL success, NSError * _Nullable error))completion NS_SWIFT_ASYNC_THROWS_ON_FALSE(1);
- (void)checkTrue:(BOOL)fail withNilError:(BOOL)nilErr completion:(void (^)(BOOL failed, NSError * _Nullable error))completion NS_SWIFT_ASYNC_THROWS_ON_TRUE(1);
- (void)checkZeroIndex:(BOOL)succeed completion:(void (^)(BOOL success, NSError * _Nullable error))completion NS_SWIFT_ASYNC_THROWS_ON_FALSE(0);
@end
NS_ASSUME_NONNULL_END
