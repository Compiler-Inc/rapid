#import "bridge.h"

NSErrorDomain const SampleErrorDomain = @"org.example.sample";
SampleIntWrap const SampleIntWrapOne = 7;
SampleCFKey const kSampleCFKeyFirst = CFSTR("first");

@implementation HostBox
@end

@implementation HostBoxNestedItem
- (NSInteger)itemValue {
    return 21;
}
@end

@implementation ErrorSource
- (SampleErrorCode)currentCode {
    return SampleErrorCodeInvalid;
}
@end
