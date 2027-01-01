func run() {
    let text = "abc"
    let units = text.utf8Span
    print(units.isKnownASCII, units.span[0], units.span[2])
}
