#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@interface Animal : NSObject
@property (nonatomic, copy) NSString *name;
@property (nonatomic) NSInteger legs;
@property (nonatomic, readonly) double weight;
@property (nonatomic, getter=isTame) BOOL tame;
@property (nonatomic, copy, nullable) NSArray<NSString *> *nicknames;
@property (nonatomic, copy) NSDictionary<NSString *, NSNumber *> *scores;
@property (nonatomic, strong, nullable) Animal *friendOfAnimal;
@property (nonatomic, weak, nullable) Animal *owner;
@property (class, nonatomic, readonly) NSInteger made;
- (instancetype)initWithName:(NSString *)name;
- (instancetype)initWithName:(NSString *)name legs:(NSInteger)legs;
+ (nullable Animal *)animalNamed:(NSString *)name;
+ (instancetype)animalWithLegs:(NSInteger)legs;
- (NSString *)describeWithPrefix:(NSString *)prefix;
- (void)addScore:(double)score forKey:(NSString *)key;
- (NSInteger)sumOf:(NSArray<NSNumber *> *)numbers;
- (id)anythingAtIndex:(NSUInteger)index;
- (CGRect)frameInsideRect:(CGRect)rect;
@end
@interface Dog : Animal
- (instancetype)initWithName:(NSString *)name legs:(NSInteger)legs NS_DESIGNATED_INITIALIZER;
- (NSString *)describeWithPrefix:(NSString *)prefix;
- (void)bark;
@end
NS_ASSUME_NONNULL_END
