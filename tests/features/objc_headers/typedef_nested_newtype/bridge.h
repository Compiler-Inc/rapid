#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@protocol Greetable
- (NSString *)greet;
@end

typedef id<Greetable> GreetableRef;

typedef NSString *TagKey NS_STRING_ENUM;
extern TagKey const TagKeyAlpha;

typedef NSString *ExtTag NS_EXTENSIBLE_STRING_ENUM;
extern ExtTag const ExtTagBeta;

@interface Container : NSObject
@end

typedef struct __attribute__((swift_name("Container.Point"))) {
    int x;
    int y;
} ContainerPoint;

typedef NS_ENUM(NSInteger, ContainerMode) {
    ContainerModeOff = 0,
    ContainerModeOn = 1
} __attribute__((swift_name("Container.Mode")));

typedef struct {
    union {
        struct {
            unsigned lo : 2;
            unsigned hi : 2;
        };
        unsigned raw;
    };
} PackedBits;

typedef struct {
    unsigned a : 1;
    unsigned b : 3;
} SimpleBits;

@interface BitUser : NSObject
- (unsigned)readPacked:(PackedBits)p simple:(SimpleBits)s;
@end

NS_ASSUME_NONNULL_END
