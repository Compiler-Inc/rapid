#import <simd/simd.h>

typedef __attribute__((__ext_vector_type__(2))) float Vec2F;
typedef __attribute__((__ext_vector_type__(3))) float Vec3F;
typedef __attribute__((__ext_vector_type__(4))) float Vec4F;
typedef __attribute__((__ext_vector_type__(4))) int Vec4I;
typedef double Vec2D __attribute__((ext_vector_type(2)));
typedef __attribute__((__ext_vector_type__(32),__aligned__(16))) char Vec32C;

typedef struct {
    vector_float2 position;
    vector_float4 color;
} SampleVertex;

typedef struct {
    Vec2F a;
    Vec3F b;
    Vec4F c;
    Vec4I d;
    Vec2D e;
    Vec32C f;
} PackedVectors;

SampleVertex make_sample_vertex(void);
