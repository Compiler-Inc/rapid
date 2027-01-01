print(extendedIgnoresCase("ALPHA"), extendedIgnoresCase("deadbeef"), extendedIgnoresCase("123456"), extendedIgnoresCase("other"))
if let a = scalarSemantics("head: \"note\"\r\nrest") {
    print(a.0, a.1 ?? "-")
}
if let b = scalarSemantics("tail\n") {
    print(b.0, b.1 ?? "-")
}
print(scalarSemantics("none") == nil)
print(dotMatchesNewlines("first\nsecond"), dotMatchesNewlines("first\nother"))
