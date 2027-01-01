func reversed(_ x: Bytes) -> Bytes {
    return Bytes(a: x.h, b: x.g, c: x.f, d: x.e, e: x.d, f: x.c, g: x.b, h: x.a)
}
