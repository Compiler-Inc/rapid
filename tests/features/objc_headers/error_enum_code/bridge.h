#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

extern NSErrorDomain const kTaskErrorDomain;

typedef NS_ERROR_ENUM(kTaskErrorDomain, TaskErrorCode) {
    kTaskErrorCodeUnknown = -1,
    kTaskErrorCodeCanceled = -5,
    kTaskErrorCodeTimeout = -6,
};

@interface TaskRunner : NSObject
- (BOOL)runMode:(NSInteger)mode error:(NSError **)error;
@end

NS_ASSUME_NONNULL_END
