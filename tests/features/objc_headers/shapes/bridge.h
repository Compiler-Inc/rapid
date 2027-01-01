#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface Shelf : NSObject
typedef NSString *ShelfLabel;
extern NSString *const ShelfDefaultLabel;
enum { ShelfRoom = 3 };
struct ShelfSpot { int row, column; };
typedef NS_ENUM(NSInteger, ShelfKind) { ShelfKindWood, ShelfKindSteel } NS_SWIFT_NAME(KindOfShelf);
typedef NS_OPTIONS(NSUInteger, ShelfMarks) { ShelfMarksOld = 1, ShelfMarksRare = 2 } NS_SWIFT_NAME(MarksOfShelf);
static inline int shelf_twice(int x) { if (x > 100) { return 0; } return x * 2; }
- (nullable NSString *)objectForKeyedSubscript:(NSString *)key;
- (void)setObject:(nullable NSString *)text forKeyedSubscript:(NSString *)key;
int shelf_count(ShelfKind kind);
- (NSNumber *)objectAtIndexedSubscript:(NSInteger)i;
- (ShelfKind)kindOf:(ShelfLabel)label marks:(ShelfMarks)marks;
- (struct ShelfSpot)spot;
@end

/* The setter stands in a category, the getter in the class. */
@interface Shelf (Set)
- (void)setObject:(NSNumber *)number atIndexedSubscript:(NSInteger)i;
@end

/* Only reads; the subclass writes too. */
@interface Drawer : NSObject {
@protected
    NSMutableArray<NSString *> *_things;
}
- (NSString *)objectAtIndexedSubscript:(NSUInteger)i;
@end
@interface OpenDrawer : Drawer
- (void)setObject:(NSString *)thing atIndexedSubscript:(NSUInteger)i;
@end

extern NSString *const ShelfDidFillNotification;
extern NSNotificationName const kShelfDidEmptyNotification;

typedef void (^ShelfTestBlock)(NSString *text);
typedef void (^ShelfFound)(NSString *_Nullable_result, NSError *_Nullable);
typedef _Nullable id (^ShelfChange)(id _Nullable value);

@interface Shelf (Blocks)
+ (void)runTestBlock:(ShelfTestBlock)block;
- (void)findText:(NSString *)text completionHandler:(ShelfFound)handler;
- (void)findSure:(NSString *)text completionHandler:(void (^)(NSString *_Nullable, NSError *_Nullable))handler;
+ (ShelfChange)change;
@end

BOOL shelf_check(int count, NSError **error);

NS_ASSUME_NONNULL_END
