#import "bridge.h"

@implementation Step
- (instancetype)initWithSide:(Side)side {
    if ((self = [super init])) {
        _side = side;
        _phase = PhaseWaiting;
    }
    return self;
}
@end

NSString *phase_name(Phase p) { return p == PhaseDone ? @"done" : nil; }
