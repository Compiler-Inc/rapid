#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
NS_ASSUME_NONNULL_BEGIN
typedef struct { int a; double b; } CPlain;
typedef struct { __unsafe_unretained id x; int n; } CWithId;
typedef NS_ENUM(NSInteger, KEnum) { KEnumA, KEnumB };
typedef NS_OPTIONS(NSUInteger, KOpts) { KOptsA = 1, KOptsB = 2 };
typedef NSString *KName NS_TYPED_ENUM;
int c_int(int a, double b, _Bool c);
void c_void(void);
CPlain c_plain(CPlain a, const CPlain *b, CPlain *c);
KEnum c_enum(KEnum a, KOpts b);
const char *c_str(const char *a, char *_Nullable b);
void c_fn(void (*f)(int), void *_Nullable ctx);
void c_blk(void (^f)(int), void (^_Nullable g)(NSString *, id));
void c_blk_ne(NS_NOESCAPE void (^f)(NSString *));
NSString *c_obj(NSString *a, NSArray<NSString *> *b, id c, id _Nullable d);
CFStringRef c_cf_get(CFStringRef a);
CF_RETURNS_RETAINED CFStringRef c_cf_ret(CFStringRef a, CFTypeRef b);
CFStringRef CMyCreateThing(CFStringRef CF_CONSUMED a);
CF_IMPLICIT_BRIDGING_ENABLED
CFStringRef CMyCopyThing(CFStringRef a);
CFStringRef CMyGetThing(CFStringRef a);
CF_IMPLICIT_BRIDGING_DISABLED
CGRect c_rect(CGRect a, CGFloat b);
Class c_cls(Class a);
SEL c_sel(SEL a);
KName c_name(KName a);
NS_RETURNS_RETAINED id c_ret(id NS_RELEASES_ARGUMENT a);
extern NSString *const CGlobal;
@protocol OProto <NSObject>
- (void)req:(NSString *)s;
@optional
- (NSInteger)opt:(id)x;
@property (nonatomic, copy) NSString *pname;
@end
@interface OBase : NSObject
- (instancetype)init;
- (instancetype)initWithName:(NSString *)n count:(NSInteger)c NS_DESIGNATED_INITIALIZER;
- (nullable instancetype)initWithPath:(NSString *)p error:(NSError **)e;
+ (instancetype)baseWithNumber:(NSInteger)n;
+ (instancetype)shared;
- (void)plain;
- (NSString *)str:(NSString *)s;
- (nullable NSString *)ostr:(nullable NSString *)s;
- (NSArray<NSString *> *)arr:(NSArray<NSString *> *)s dict:(NSDictionary<NSString *, id> *)d;
- (id)any:(id)x;
- (BOOL)save:(NSString *)p error:(NSError **)e;
- (nullable NSString *)loadAndReturnError:(NSError **)e;
- (BOOL)flag:(BOOL)b;
- (void)cb:(void (^)(NSString *, NSError *_Nullable))h;
- (void)cbne:(NS_NOESCAPE void (^)(id))h;
- (void)fetchWithCompletionHandler:(void (^)(NSString *_Nullable, NSError *_Nullable))h;
- (void)waitWithCompletionHandler:(void (^)(void))h;
- (OBase *)copyThing;
- (OBase *)newThing;
- (OBase *)mutableCopyThing;
- (OBase *)initThing:(int)x __attribute__((objc_method_family(none)));
- (OBase *)retd NS_RETURNS_RETAINED;
- (void)eat:(OBase *)NS_RELEASES_ARGUMENT x;
- (void)selfeat __attribute__((ns_consumes_self));
- (void *)inner NS_RETURNS_INNER_POINTER;
- (const char *)utf;
- (CGRect)rect:(CGRect)r;
- (Class)k:(Class)c;
- (id<OProto>)proto:(id<OProto>)p;
- (KName)nm:(KName)n;
- (KEnum)en:(KEnum)e opt:(KOpts)o;
- (void)out:(NSString *_Nullable *_Nonnull)o num:(NSInteger *)n;
- (void (^)(int))blockret;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, strong, nullable) OBase *next;
@property (nonatomic, weak) id<OProto> del;
@property (nonatomic) NSInteger count;
@property (nonatomic, copy, nullable) void (^handler)(NSInteger);
@property (class, nonatomic, readonly) OBase *cur;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
- (void)setObject:(id)o atIndexedSubscript:(NSUInteger)i;
@end
@interface OGen<__covariant T> : NSObject
- (T)get;
- (void)put:(T)x;
- (NSArray<T> *)all;
@end
NS_ASSUME_NONNULL_END
@interface Blk : NSObject
- (void)mapString:(NSString * _Nonnull (^ _Nonnull)(NSString * _Nonnull, BOOL))f;
- (NSError * _Nonnull)lastProblem;
- (NSDate * _Nonnull)when;
- (void (^ _Nonnull)(NSString * _Nonnull))handler;
- (NSString * _Nonnull (^ _Nonnull)(void))maker;
@property (nonnull, copy) NSString *title;
@property (nullable, copy) NSArray<NSString *> *list;
@property (readonly, nonnull) NSObject *newest;
@property (readonly, nonnull) NSObject *newThing;
- (void)load:(NSInteger)n completionHandler:(void (^ _Nonnull)(NSString * _Nonnull, BOOL))done;
- (void)save:(NSInteger)n completionHandler:(void (^ _Nonnull)(NSString * _Nullable, NSError * _Nullable))done;
@end
