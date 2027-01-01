func copyFirst<T>(_ a: inout T, _ b: inout T) {
    let kept = a
    b = kept
    a = kept
}
