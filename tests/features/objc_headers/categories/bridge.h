#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
extern NSString *const PlainKey;
@interface Stack<T> : NSObject
- (void)push:(T)item;
- (nullable T)pop;
@property (class, nonatomic, readonly) NSInteger made;
@property (nonatomic, readonly) NSArray<T> *items;
@end
@interface NSString (Extra)
@property (nonatomic, readonly) NSInteger vowels;
- (NSString *)twice NS_SWIFT_NAME(doubled());
@end
NS_SWIFT_NAME(Engine) @interface XEngine : NSObject
- (NSInteger)power NS_REFINED_FOR_SWIFT;
- (void)startWithSpeed:(double)speed options:(NSStringCompareOptions)options;
@property (nonatomic, readonly) double speed;
@end
@interface XEngine (More)
- (NSInteger)gearForSpeed:(double)speed;
+ (NSString *)kind;
@end
NS_ASSUME_NONNULL_END
