#import <Foundation/NSObject.h>
#include <objc/runtime.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

typedef uint64_t Word;
typedef struct { Word first, second, third; } Triple;

static unsigned released;

@interface P29Token : NSObject
+ (instancetype)token;
@end

@implementation P29Token
+ (instancetype)token { return [[[self alloc] init] autorelease]; }
- (void)dealloc {
    ++released;
    [super dealloc];
}
@end

@protocol P29Optional
@optional
- (Word)adjust:(Word)x;
@end

__attribute__((objc_root_class))
@interface P29Counter <P29Optional> {
    Class isa;
@public
    Word seed;
}
+ (Class)class;
+ (Word)change:(Word)x;
- (Word)change:(Word)x;
- (BOOL)respondsToSelector:(SEL)query;
- (double)blend:(double)x with:(Word)y;
- (Triple)mix:(Word)a scale:(double)s b:(Word)b c:(Word)c d:(Word)d e:(Word)e
            f:(Word)f g:(Word)g h:(Word)h shift:(double)t;
@end

@interface P29Middle : P29Counter
@end
@interface P29Leaf : P29Middle
@end

@implementation P29Counter
+ (Class)class { return self; }
+ (Word)change:(Word)x { return x + 37; }
- (Word)change:(Word)x { return seed + x; }
- (BOOL)respondsToSelector:(SEL)query {
    return class_respondsToSelector(object_getClass(self), query);
}
- (double)blend:(double)x with:(Word)y {
    return x * 2 + (double)y - (double)seed;
}
- (Triple)mix:(Word)a scale:(double)s b:(Word)b c:(Word)c d:(Word)d e:(Word)e
            f:(Word)f g:(Word)g h:(Word)h shift:(double)t {
    CHECK(a == 1 && b == 2 && c == 3 && d == 4 && e == 5 && f == 6);
    CHECK(g == UINT64_MAX && h == 81 && s == -7.25 && t == 11.5);
    return (Triple){seed + h, g - e, (Word)((t - s) * 4)};
}
@end

@implementation P29Middle
+ (Word)change:(Word)x { return x + 91; }
- (Word)change:(Word)x { return seed - x; }
@end

@implementation P29Leaf
+ (Word)change:(Word)x { return x * 13; }
- (Word)change:(Word)x { return seed ^ x; }
- (Word)adjust:(Word)x { return seed * 7 + x; }
@end

extern SEL probe_selector(void);
extern Word probe_instance(P29Counter *, Word);
extern Word probe_class(Class, Word);
extern Word probe_super(P29Middle *, P29Counter *, Word);
extern Word probe_class_super(Class, Class, Word);
extern Word probe_entry(P29Counter *, SEL, Word);
extern P29Token *probe_retained(Class) __attribute__((ns_returns_retained));
extern P29Token *probe_autoreleased(Class, SEL, P29Token *);
extern Word probe_optional(P29Counter *, Word, Word);
extern double probe_blend(P29Counter *, double, Word);
extern Triple probe_wide(P29Counter *, Word, double, Word, Word, Word, Word, Word, Word, Word, double);

int main(void) {
    P29Token *owned;
    @autoreleasepool {
        owned = probe_retained([P29Token class]);
        CHECK(owned && released == 0);
    }
    CHECK(released == 0);
    [owned release];
    CHECK(released == 1);
    @autoreleasepool {
        P29Token *value = [[P29Token alloc] init];
        CHECK(probe_autoreleased([P29Token class], @selector(token), value) == value);
        CHECK(released == 1);
    }
    CHECK(released == 2);
    P29Counter *root = class_createInstance([P29Counter class], 0);
    P29Leaf *leaf = class_createInstance([P29Leaf class], 0);
    CHECK(root && leaf);
    root->seed = 23;
    leaf->seed = 101;
    CHECK(sel_isEqual(probe_selector(), @selector(change:)));
    CHECK(probe_instance(root, 19) == 42);
    CHECK(probe_instance(leaf, 19) == (101 ^ 19));
    CHECK(probe_class([P29Counter class], 7) == 44);
    CHECK(probe_class([P29Leaf class], 7) == 91);
    /* Lexical lookup starts above Middle even on a Leaf. */
    CHECK(probe_super(leaf, leaf, 19) == 120);
    CHECK(probe_class_super([P29Leaf class], [P29Leaf class], 7) == 44);
    CHECK(probe_entry(leaf, @selector(change:), UINT64_MAX - 29) == UINT64_MAX - 29);
    CHECK(probe_optional(root, 29, 912) == 912);
    CHECK(probe_optional(leaf, 29, 912) == 736);
    CHECK(probe_blend(root, -1.75, 5) == -21.5);
    Triple t = probe_wide(leaf, 1, -7.25, 2, 3, 4, 5, 6, UINT64_MAX, 81, 11.5);
    CHECK(t.first == 182 && t.second == UINT64_MAX - 5 && t.third == 75);
    object_dispose(leaf);
    object_dispose(root);
    puts("P29 instance, class, super, optional and aggregate messages passed");
    return 0;
}
