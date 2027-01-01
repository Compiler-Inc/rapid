func either(_ first: Bool, _ second: @autoclosure () -> Bool) -> Bool {
    if first {
        return true
    }
    return second()
}
