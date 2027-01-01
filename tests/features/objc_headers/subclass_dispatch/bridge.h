#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@protocol Inspectable <NSObject>
- (NSInteger)inspectCode;
@end

@interface Vehicle : NSObject
@property (nonatomic, copy) NSString *name;
@property (nonatomic) NSInteger wheels;
- (instancetype)initWithName:(NSString *)name wheels:(NSInteger)wheels NS_DESIGNATED_INITIALIZER;
- (NSString *)summary;
+ (NSString *)category;
@end
NS_ASSUME_NONNULL_END
