#include "vectors.h"

SampleVertex make_sample_vertex(void) {
    SampleVertex v;
    v.position = (vector_float2){ 250.0f, -250.0f };
    v.color = (vector_float4){ 1.0f, 0.5f, 0.25f, 1.0f };
    return v;
}
