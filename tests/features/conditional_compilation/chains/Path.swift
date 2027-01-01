struct P { var a = Inner(); struct Inner { var b = 7; var c = "s" } }
func k() -> KeyPath<P, Int> {
    \P.a
        #if os(macOS)
        .b
        #else
        .c.count
        #endif
}
