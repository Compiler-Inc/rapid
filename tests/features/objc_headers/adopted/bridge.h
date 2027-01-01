#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@protocol Named <NSObject>
@property (nonatomic, readonly, copy) NSString *title;
- (instancetype)initWithTitle:(NSString *)title;
+ (NSInteger)limit;
@end
@protocol Counted <Named>
@property (nonatomic) NSInteger count;
- (void)add:(NSInteger)n;
@optional
- (NSString *)extraFor:(NSInteger)n;
@end
@interface Box : NSObject <Counted>
- (NSInteger)twice;
@end
@interface Plain : NSObject
@property (nonatomic) NSInteger seen;
@end
@interface Plain (Copying) <NSCopying>
@end
@interface Pair<A : id<Named>, B : NSArray<id<Named>> *> : NSObject
- (instancetype)initWithFirst:(A)first rest:(B)rest;
@property (nonatomic, readonly) A first;
@property (nonatomic, readonly) B rest;
@end
NSInteger totalOf(NSArray<id<Counted>> *all);
NS_ASSUME_NONNULL_END
