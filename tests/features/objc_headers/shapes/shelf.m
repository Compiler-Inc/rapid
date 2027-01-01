#import "bridge.h"

NSString *const ShelfDefaultLabel = @"plain";
NSString *const ShelfDidFillNotification = @"filled";
NSNotificationName const kShelfDidEmptyNotification = @"emptied";

int shelf_count(ShelfKind kind) { return kind == ShelfKindSteel ? 7 : 5; }

@implementation Shelf {
    NSMutableDictionary *_texts;
    NSMutableDictionary *_numbers;
}
- (instancetype)init {
    if ((self = [super init])) {
        _texts = [NSMutableDictionary new];
        _numbers = [NSMutableDictionary new];
    }
    return self;
}
- (NSString *)objectForKeyedSubscript:(NSString *)key { return _texts[key]; }
- (void)setObject:(NSString *)text forKeyedSubscript:(NSString *)key {
    if (text) _texts[key] = text;
    else [_texts removeObjectForKey:key];
}
- (NSNumber *)objectAtIndexedSubscript:(NSInteger)i { return _numbers[@(i)] ?: @(-i); }
- (void)setObject:(NSNumber *)number atIndexedSubscript:(NSInteger)i { _numbers[@(i)] = number; }
- (ShelfKind)kindOf:(ShelfLabel)label marks:(ShelfMarks)marks {
    return [label isEqualToString:ShelfDefaultLabel] && (marks & ShelfMarksRare) ? ShelfKindSteel : ShelfKindWood;
}
- (struct ShelfSpot)spot { return (struct ShelfSpot){4, 9}; }
+ (void)runTestBlock:(ShelfTestBlock)block { block(@"ran"); }
- (void)findText:(NSString *)text completionHandler:(ShelfFound)handler { handler(_texts[text], nil); }
- (void)findSure:(NSString *)text completionHandler:(void (^)(NSString *, NSError *))handler {
    if (_texts[text]) handler(_texts[text], nil);
    else handler(nil, [NSError errorWithDomain:@"shelf" code:4 userInfo:nil]);
}
+ (ShelfChange)change { return ^id(id value) { return value ? [value description] : nil; }; }
@end

@implementation Drawer
- (instancetype)init {
    if ((self = [super init])) _things = [@[@"cup", @"pan"] mutableCopy];
    return self;
}
- (NSString *)objectAtIndexedSubscript:(NSUInteger)i { return _things[i]; }
@end
@implementation OpenDrawer
- (void)setObject:(NSString *)thing atIndexedSubscript:(NSUInteger)i { _things[i] = thing; }
@end

BOOL shelf_check(int count, NSError **error) {
    if (count > 0) return YES;
    if (error) *error = [NSError errorWithDomain:@"shelf" code:count userInfo:nil];
    return NO;
}
