/* Types and macros of the SDK in a header of ours. */
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include <simd/simd.h>
struct Frame { CGRect r; NSInteger n; NSUInteger u; CGFloat f; BOOL b; NSRange range; CGAffineTransform m; };
typedef CGFloat Measure;
void lay_out(CGRect frame, CGSize *size, NSUInteger count, BOOL on, Measure m, CGRectEdge edge);
static inline CGFloat width_of(CGRect r) { return r.size.width * 2; }
typedef NS_ENUM(NSInteger, Shape) { ShapeRound, ShapeFlat };
typedef NS_CLOSED_ENUM(NSInteger, Steady) { SteadyOne, SteadyTwo };
typedef NS_OPTIONS(NSUInteger, Marks) { MarksNone = 0, MarksBold = 1 << 0, MarksThin = 1 << 1 };
FOUNDATION_EXPORT double const FrameVersionNumber;
/* Left out: vectors, objects, arrays without a size. */
void vectors(simd_float4 v);
extern NSString *const FrameName;
FOUNDATION_EXPORT const unsigned char FrameVersionString[];
