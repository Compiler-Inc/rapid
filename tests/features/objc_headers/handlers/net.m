#import "bridge.h"
@implementation Net
- (void)eachUpTo:(NSInteger)n do:(void (NS_NOESCAPE ^)(NSInteger, BOOL *))body { BOOL s = NO; for (NSInteger i = 0; i < n && !s; i++) body(i, &s); }
- (void)fetchName:(NSString *)name completionHandler:(void (^)(NSString *, NSError *))handler {
    if (name.length) handler([name stringByAppendingString:@"!"], nil);
    else handler(nil, [NSError errorWithDomain:@"net" code:4 userInfo:nil]);
}
- (void)waitWithCompletion:(void (^)(void))completion { completion(); }
- (void)finish:(Done)done { if (done) done(@"done", YES); if (_last) _last(@"last", NO); }
@end
