// Classes of a header and what becomes of the inits that they inherit; see stock.sh.
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@protocol PI
- (instancetype)initWithP:(int)p;
@end
@protocol PO
@optional
- (instancetype)initWithO:(int)o;
@end
@interface Root : NSObject
- (instancetype)initWithA:(int)a NS_DESIGNATED_INITIALIZER;
- (instancetype)initWithB:(int)b;
- (nullable instancetype)initWithN:(int)n error:(NSError **)e NS_DESIGNATED_INITIALIZER;
+ (instancetype)rootWithF:(int)f;
+ (Root *)rootWithG:(int)g;
- (instancetype)initWithDep:(int)a NS_DESIGNATED_INITIALIZER __attribute__((availability(ios,introduced=27.0)));
- (instancetype)initWithUna:(int)a NS_UNAVAILABLE;
- (instancetype)initWithRen:(int)a NS_SWIFT_NAME(init(renamed:));
@end
@interface Root (Cat)
- (instancetype)initWithCat:(int)c;
@end
@interface Plain : Root
@end
@interface Two : Plain
@end
@interface Own : Root
- (instancetype)initWithC:(int)c NS_DESIGNATED_INITIALIZER;
@end
@interface OwnSub : Own
@end
@interface OwnConf : Root <PI>
- (instancetype)initWithC:(int)c NS_DESIGNATED_INITIALIZER;
@end
@interface OwnConv : Root
- (instancetype)initWithD:(int)d;
@end
@interface Again : Root
- (instancetype)initWithA:(int)a;
@end
@interface Hidden : Root
- (instancetype)initWithA:(int)a NS_UNAVAILABLE;
@end
@interface HiddenSub : Hidden
@end
@interface NoInit : Root
- (instancetype)init NS_UNAVAILABLE;
+ (instancetype)new NS_UNAVAILABLE;
@end
@interface NoDes : NSObject
- (instancetype)initWithE:(int)e;
@end
@interface NoDesSub : NoDes
@end
@interface Conf : Root <PI>
@end
@interface ConfO : Root <PO>
@end
@interface ConfSub : Conf
@end
@interface Gen<T> : Root
- (instancetype)initWithT:(T)t NS_DESIGNATED_INITIALIZER;
@end
@interface GenSub : Gen<NSString *>
@end
@interface GenSub2<U> : Gen<U>
@end
@interface Bare : NSObject
@end
NS_ASSUME_NONNULL_END
