#import "bridge.h"

@implementation SAMPLE_TYPE(PixelHolder) {
    CVPixelBufferRef _pixelBuffer;
    NSInteger _scale;
}

- (instancetype)initWithPixelBuffer:(CVPixelBufferRef)pixelBuffer {
    return [self initWithPixelBuffer:pixelBuffer scale:1];
}

- (instancetype)initWithPixelBuffer:(CVPixelBufferRef)pixelBuffer scale:(NSInteger)scale {
    self = [super init];
    if (self) {
        _pixelBuffer = CVPixelBufferRetain(pixelBuffer);
        _scale = scale;
    }
    return self;
}

- (void)dealloc {
    CVPixelBufferRelease(_pixelBuffer);
}

- (CVPixelBufferRef)pixelBuffer { return _pixelBuffer; }
- (NSInteger)scale { return _scale; }
- (NSInteger)width { return (NSInteger)CVPixelBufferGetWidth(_pixelBuffer); }
- (NSInteger)pixelWidth { return self.width * _scale; }
- (BOOL)matchesBuffer:(CVPixelBufferRef)other { return other == _pixelBuffer; }

@end

@implementation SAMPLE_TYPE(FramePacket) {
    id<SAMPLE_TYPE(FrameSource)> _source;
}

- (instancetype)initWithSource:(id<SAMPLE_TYPE(FrameSource)>)source {
    self = [super init];
    if (self) _source = source;
    return self;
}

- (id<SAMPLE_TYPE(FrameSource)>)source { return _source; }

@end
