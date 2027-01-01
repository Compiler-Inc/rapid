#import "bridge.h"
static BOOL fail(NSError **e, NSInteger code) {
    if (e) *e = [NSError errorWithDomain:@"job" code:code userInfo:nil];
    return NO;
}
@implementation Job { NSString *_text; }
- (instancetype)initWithText:(NSString *)text error:(NSError **)error {
    if (!text.length) { fail(error, 8); return nil; }
    if ((self = [super init])) _text = [text copy];
    return self;
}
- (BOOL)run:(NSInteger)n error:(NSError **)e { return n ? fail(e, n) : YES; }
- (NSString *)loadAndReturnError:(NSError **)e { if (_text) return _text; fail(e, 9); return nil; }
- (NSArray *)linesOfFile:(NSString *)file error:(NSError **)e { return [file componentsSeparatedByString:@"/"]; }
- (BOOL)check:(NSError **)e { return fail(e, 1); }
@end
