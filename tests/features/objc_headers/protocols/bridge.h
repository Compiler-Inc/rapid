#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Player;
@protocol PlayerDelegate <NSObject>
- (void)player:(Player *)player didReach:(NSInteger)position;
- (BOOL)playerShouldStop:(Player *)player;
@optional
- (NSString *)titleForPlayer:(Player *)player;
@property (nonatomic, readonly) NSInteger limit;
@end
@protocol Counting <NSObject>
@property (nonatomic, readonly) NSInteger count;
- (void)add:(NSInteger)n;
@end
@interface Player : NSObject <Counting>
@property (nonatomic, weak, nullable) id<PlayerDelegate> delegate;
- (NSString *)play:(NSInteger)steps;
- (NSInteger)total:(NSArray<id<Counting>> *)all;
@end
NSInteger limitOf(id<PlayerDelegate> d);
NS_ASSUME_NONNULL_END
