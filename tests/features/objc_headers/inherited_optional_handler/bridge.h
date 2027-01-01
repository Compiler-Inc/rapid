#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@protocol BaseTaskHandler <NSObject>
@optional
- (void)performTask:(nullable NSMutableURLRequest *)request
  completionHandler:(void (^)(NSError *_Nullable error))handler;
@end

@protocol RefinedTaskHandler <BaseTaskHandler>
@required
- (void)performTask:(nullable NSMutableURLRequest *)request
  completionHandler:(void (^)(NSError *_Nullable error))handler;
@end

void callBaseHandler(id<BaseTaskHandler> handler, NSMutableURLRequest *_Nullable req, void (^done)(NSError *_Nullable));
void callRefinedHandler(id<RefinedTaskHandler> handler, NSMutableURLRequest *_Nullable req, void (^done)(NSError *_Nullable));
NS_ASSUME_NONNULL_END
