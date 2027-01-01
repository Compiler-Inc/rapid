@propertyWrapper struct W16<T> { var wrappedValue: T; var projectedValue: Int { 1 } }
struct S16 { @W16 var a = 1; @W16 var b: String = "x"; var c = true }
func runMirrorWrapper() { for c in Mirror(reflecting: S16()).children { print(c.label!, c.value, type(of: c.value)) }; print(S16()) }
