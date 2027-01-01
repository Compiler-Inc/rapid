#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@interface Job : NSObject
- (BOOL)run:(NSInteger)n error:(NSError **)error;
- (nullable NSString *)loadAndReturnError:(NSError **)error;
- (nullable NSArray<NSString *> *)linesOfFile:(NSString *)file error:(NSError *__autoreleasing _Nullable *_Nullable)error;
- (nullable instancetype)initWithText:(NSString *)text error:(NSError **)error;
- (BOOL)check:(NSError **)error NS_SWIFT_NOTHROW;
@end
NS_ASSUME_NONNULL_END
