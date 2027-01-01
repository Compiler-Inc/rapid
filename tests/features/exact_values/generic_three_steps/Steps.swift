func exchange<T>(_ a: inout T, _ b: inout T) {
    let kept = a
    a = b
    b = kept
}
