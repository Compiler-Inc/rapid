struct S {
    var x: some Equatable = 42
}
func assignOutside() {
    var s = S()
    s.x = 7
}
