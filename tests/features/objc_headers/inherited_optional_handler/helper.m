#import "bridge.h"
void callBaseHandler(id<BaseTaskHandler> handler, NSMutableURLRequest *req, void (^done)(NSError *)) {
    [handler performTask:req completionHandler:done];
}
void callRefinedHandler(id<RefinedTaskHandler> handler, NSMutableURLRequest *req, void (^done)(NSError *)) {
    [handler performTask:req completionHandler:done];
}
