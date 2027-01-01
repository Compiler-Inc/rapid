func callVoidAsAny(_ f: @escaping () -> Void) -> Any {
    let g: () -> Any = f
    return g()
}
