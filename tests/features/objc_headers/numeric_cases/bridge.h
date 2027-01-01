#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, TurnAngle) {
  TurnAngle_0 = 0,
  TurnAngle_90 = 90,
  TurnAngle_180 = 180,
  TurnAngle_270 = 270,
};

typedef NS_ENUM(NSInteger, MixedStep) {
  MixedStep_0 = 0,
  MixedStep_1 = 1,
  MixedStep_Custom = 2,
};

typedef NS_CLOSED_ENUM(NSInteger, ClosedTurn) {
  ClosedTurn_0 = 0,
  ClosedTurn_90 = 90,
};

typedef NS_OPTIONS(NSUInteger, BitMask) {
  BitMask_0 = 0,
  BitMask_1 = 1 << 0,
  BitMask_2 = 1 << 1,
  BitMask_Custom = 1 << 2,
};

typedef NS_ENUM(NSInteger, WordCase) {
  WordCase_Alpha = 0,
  WordCase_Beta = 1,
};

typedef NS_ENUM(NSInteger, DoubleUnder) {
  DoubleUnder__Alpha = 0,
  DoubleUnder__Beta = 1,
};

typedef NS_ENUM(NSInteger, DoubleUnderDigit) {
  DoubleUnderDigit__0 = 0,
  DoubleUnderDigit__90 = 90,
  DoubleUnderDigit__Other = 1,
};

@interface Dial : NSObject
@property (nonatomic, readonly) TurnAngle angle;
- (instancetype)initWithAngle:(TurnAngle)angle;
@end

NS_ASSUME_NONNULL_END
