#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
typedef void (^Done)(NSString *text, BOOL ok);
@interface Net : NSObject
- (void)eachUpTo:(NSInteger)n do:(void (NS_NOESCAPE ^)(NSInteger i, BOOL *stop))body;
- (void)fetchName:(NSString *)name completionHandler:(void (^)(NSString *_Nullable text, NSError *_Nullable error))handler;
- (void)waitWithCompletion:(void (^)(void))completion;
- (void)finish:(nullable Done)done;
@property (nonatomic, copy, nullable) NSInteger (^map)(NSInteger);
@property (nonatomic, copy, nullable) Done last;
@end
NS_ASSUME_NONNULL_END
