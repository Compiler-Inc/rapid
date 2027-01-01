#import <Foundation/Foundation.h>
#import <CoreVideo/CoreVideo.h>

#define SAMPLE_CONCAT_H(a, b) a##b
#define SAMPLE_CONCAT(a, b) SAMPLE_CONCAT_H(a, b)
#define SAMPLE_PREFIX
#define SAMPLE_TYPE(name) SAMPLE_CONCAT(SAMPLE_PREFIX, name)

NS_ASSUME_NONNULL_BEGIN

@protocol SAMPLE_TYPE
(FrameSource)<NSObject>
@property(nonatomic, readonly) NSInteger width;
@end

@interface SAMPLE_TYPE (PixelHolder) : NSObject <SAMPLE_TYPE(FrameSource)>
@property(nonatomic, readonly) CVPixelBufferRef pixelBuffer;
@property(nonatomic, readonly) NSInteger scale;
- (instancetype)initWithPixelBuffer:(CVPixelBufferRef)pixelBuffer;
- (instancetype)initWithPixelBuffer:(CVPixelBufferRef)pixelBuffer scale:(NSInteger)scale;
- (NSInteger)pixelWidth;
- (BOOL)matchesBuffer:(CVPixelBufferRef)other;
@end

@interface SAMPLE_TYPE (FramePacket) : NSObject
@property(nonatomic, readonly) id<SAMPLE_TYPE(FrameSource)> source;
- (instancetype)init NS_UNAVAILABLE;
- (instancetype)initWithSource:(id<SAMPLE_TYPE(FrameSource)>)source;
@end

NS_ASSUME_NONNULL_END
