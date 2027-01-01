#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface HostBox : NSObject
@end

__attribute__((swift_name("HostBox.NestedItem")))
@interface HostBoxNestedItem : NSObject
- (NSInteger)itemValue;
@end

__attribute__((swift_name("HostBox.NestedProto")))
@protocol HostBoxNestedProto <NSObject>
- (NSInteger)protoScore;
@end

extern NSErrorDomain const SampleErrorDomain;
typedef NS_ERROR_ENUM(SampleErrorDomain, SampleErrorCode) {
    SampleErrorCodeMissing = 1,
    SampleErrorCodeInvalid = 2
};

typedef NS_ERROR_ENUM(SampleErrorDomain, NestedSampleErrorCode) {
    NestedSampleErrorCodeDenied = 5
} __attribute__((swift_name("HostBox.NestedError")));

typedef CF_ENUM(NSInteger, SampleCFEnum) {
    SampleCFEnumIdle = 0,
    SampleCFEnumActive = 1
};

typedef CF_OPTIONS(NSUInteger, SampleCFOptions) {
    SampleCFOptionsNone = 0,
    SampleCFOptionsRead = 1 << 0,
    SampleCFOptionsWrite = 1 << 1
};

typedef int SampleIntWrap __attribute__((swift_wrapper(struct)));
extern SampleIntWrap const SampleIntWrapOne;

typedef CFStringRef SampleCFKey __attribute__((swift_wrapper(struct)));
extern SampleCFKey const kSampleCFKeyFirst;

@interface ErrorSource : NSObject
- (SampleErrorCode)currentCode;
@end

NS_ASSUME_NONNULL_END
