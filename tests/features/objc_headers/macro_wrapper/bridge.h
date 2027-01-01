#import <Foundation/Foundation.h>

#define K_CONCAT_H(a, b) a##b
#define K_CONCAT(a, b) K_CONCAT_H(a, b)
#define K_PREFIX
#define K_TYPE(name) K_CONCAT(K_PREFIX, name)
#define K_ALIAS K_TYPE

NS_ASSUME_NONNULL_BEGIN

@protocol K_TYPE
(Receiver);
@protocol K_TYPE
(Marker);

@interface K_TYPE (Box) : NSObject
@property(nonatomic, readonly) NSInteger value;
- (instancetype)initWithValue:(NSInteger)value;
- (NSInteger)doubleValue;
@end

@protocol K_TYPE
(Listener)<NSObject>
- (NSInteger)onStep:(NSInteger)n;
@end

@protocol K_TYPE

(Marker)<NSObject>
- (NSInteger)tag;
@end

@protocol K_ALIAS
(Ping)<NSObject>
- (NSInteger)ping:(NSInteger)x;
@end

@interface K_TYPE (Session) : NSObject <K_TYPE(Listener), K_TYPE(Marker), K_ALIAS(Ping)>
@property(nonatomic, readonly) NSInteger total;
- (instancetype)initWithStart:(NSInteger)start;
@end

@interface K_TYPE (Session)
(Extra)
- (NSInteger)bonus:(NSInteger)x;
@end

@interface K_TYPE (ForwardHost) : NSObject
@property(nonatomic, weak, nullable) id<K_TYPE(Receiver)> receiver;
- (NSInteger)notify:(NSInteger)x;
@end

@protocol K_TYPE
(Receiver)<NSObject>
- (NSInteger)receive:(NSInteger)x;
@end

NS_ASSUME_NONNULL_END
