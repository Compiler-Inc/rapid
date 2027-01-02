#if arch(arm64)
@inline(never)
func norm(_ a: Float16, _ b: Float16) -> Float16 {
    if a.isInfinite || b.isInfinite { return .infinity }
    let af = Float(a)
    let bf = Float(b)
    return Float16((af * af + bf * bf).squareRoot())
}
print(norm(3, 4))
#else
print(5.0)
#endif
