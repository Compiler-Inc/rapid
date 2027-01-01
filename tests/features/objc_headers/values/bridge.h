#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, Phase) { PhaseWaiting = -1, PhaseRunning, PhaseDone, PhaseLast = PhaseDone };
typedef NS_CLOSED_ENUM(uint8_t, Side) { SideLeft = 3, SideRight = 7 };
typedef NS_OPTIONS(NSUInteger, Flags) { FlagsNone = 0, FlagsWarm = 1 << 0, FlagsDry = 1 << 3, FlagsAll = FlagsWarm | FlagsDry };
typedef enum { PlainOne = 1, PlainTwo } Plain;

static inline Phase phase_after(Phase p) { return (Phase)(p + 1); }
static inline Flags flags_of(Side s) { return s == SideLeft ? FlagsAll : FlagsDry; }
NSString *_Nullable phase_name(Phase p);

@interface Step : NSObject
@property (nonatomic) Phase phase;
@property (nonatomic) Flags flags;
@property (nonatomic, readonly) Side side;
- (instancetype)initWithSide:(Side)side;
@end

NS_ASSUME_NONNULL_END
