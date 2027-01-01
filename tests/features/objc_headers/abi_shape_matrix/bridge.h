#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, ShapeStatus) {
    ShapeStatusOk = 0,
    ShapeStatusPending = 1,
    ShapeStatusFailed = 2,
};

@interface AbiMatrix : NSObject
/* 1. 2-arg (BOOL, NSError?) -> Void, throws on false (HealthKit shape) */
- (void)voidFalse:(NSInteger)mode completion:(void (^)(BOOL ok, NSError * _Nullable error))completion
    __attribute__((swift_async_error(zero_argument, 1)));

/* 2. 2-arg (BOOL, NSError?) -> Void, throws on true (NS_SWIFT_ASYNC_THROWS_ON_TRUE shape) */
- (void)voidTrue:(NSInteger)mode completion:(void (^)(BOOL bad, NSError * _Nullable error))completion
    __attribute__((swift_async_error(nonzero_argument, 1)));

/* 3. 3-arg (BOOL, NSUInteger, NSError?) -> UInt, throws on false (deleteObjectsOfType shape) */
- (void)countFalse:(NSInteger)mode completion:(void (^)(BOOL ok, NSUInteger count, NSError * _Nullable error))completion
    __attribute__((swift_async_error(zero_argument, 1)));

/* 4. 3-arg (NSUInteger, BOOL, NSError?) -> UInt, throws on false at arg 2 */
- (void)countFlagSecond:(NSInteger)mode completion:(void (^)(NSUInteger count, BOOL ok, NSError * _Nullable error))completion
    __attribute__((swift_async_error(zero_argument, 2)));

/* 5. 3-arg (BOOL, NSInteger, NSError?) -> Int, throws on true */
- (void)valueTrue:(NSInteger)mode completion:(void (^)(BOOL bad, NSInteger val, NSError * _Nullable error))completion
    __attribute__((swift_async_error(nonzero_argument, 1)));

/* 6. 4-arg (BOOL, NSString?, NSInteger, NSError?) -> (String, Int), throws on false */
- (void)pairFalse:(NSInteger)mode completion:(void (^)(BOOL ok, NSString * _Nullable label, NSInteger val, NSError * _Nullable error))completion
    __attribute__((swift_async_error(zero_argument, 1)));

/* 7. swift_async_error(zero_argument, 0): ignored by Swift importer (LAContext shape) */
- (void)argZeroIgnored:(NSInteger)mode completion:(void (^)(BOOL ok, NSError * _Nullable error))completion
    __attribute__((swift_async_error(zero_argument, 0)));

/* 8. Error-first (NSError?, NSString?) -> String (SKTextureAtlas / AVSystemRouteSession shape) */
- (void)errFirst:(NSInteger)mode completion:(void (^)(NSError * _Nullable error, NSString * _Nullable value))completion;

/* 9. Error-first + flag-second (NSError?, BOOL, NSUInteger) -> UInt */
- (void)errFirstFlagSecond:(NSInteger)mode completion:(void (^)(NSError * _Nullable error, BOOL ok, NSUInteger count))completion
    __attribute__((swift_async_error(zero_argument, 2)));

/* 10. sync swift_error(zero_result) returning NSUInteger (CHHapticEngine shape) */
- (NSUInteger)errZeroUInt:(NSInteger)mode error:(NSError **)error
    __attribute__((swift_error(zero_result)));

/* 11. sync swift_error(zero_result) returning BOOL -> Void */
- (BOOL)errZeroBool:(NSInteger)mode error:(NSError **)error
    __attribute__((swift_error(zero_result)));

/* 12. sync swift_error(nonzero_result) returning BOOL -> Void */
- (BOOL)errNonzeroBool:(NSInteger)mode error:(NSError **)error
    __attribute__((swift_error(nonzero_result)));

/* 13. sync swift_error(nonzero_result) returning NSInteger -> Void */
- (NSInteger)errNonzeroInt:(NSInteger)mode error:(NSError **)error
    __attribute__((swift_error(nonzero_result)));

/* 14. sync swift_error(nonnull_error) returning NSUInteger (CoreData countForFetchRequest shape) */
- (NSUInteger)errNonnullUInt:(NSInteger)mode error:(NSError **)error
    __attribute__((swift_error(nonnull_error)));

/* 15. sync swift_error(nonnull_error) returning enum (AVAudioEngine renderOffline shape) */
- (ShapeStatus)errNonnullEnum:(NSInteger)mode error:(NSError **)error
    __attribute__((swift_error(nonnull_error)));

/* 16. sync non-trailing NSError** parameter (Contacts/AVAudioNode shape) */
- (BOOL)innerError:(NSInteger)mode error:(NSError **)error usingBlock:(void (NS_NOESCAPE ^)(NSInteger))block;

/* 17. sync swift_error(null_result) returning nullable NSString* (CHHapticPattern shape) */
- (nullable NSString *)errNullObj:(NSInteger)mode error:(NSError **)error
    __attribute__((swift_error(null_result)));

@end

NS_ASSUME_NONNULL_END
