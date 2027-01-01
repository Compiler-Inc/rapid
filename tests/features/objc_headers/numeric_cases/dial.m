#import "bridge.h"

@implementation Dial
- (instancetype)initWithAngle:(TurnAngle)angle {
  if ((self = [super init])) {
    _angle = angle;
  }
  return self;
}
@end
