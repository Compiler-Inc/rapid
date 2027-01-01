struct SpanBox: ~Escapable {
    var value: Int
}
func overwrite(_ dst: inout SpanBox, with src: SpanBox) {
    dst = src
}
