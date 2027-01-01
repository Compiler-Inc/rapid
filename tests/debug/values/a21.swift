@propertyWrapper struct Clamped { private var v: Int;
init(wrappedValue: Int) { v = min(wrappedValue, 10) }
var wrappedValue: Int { get { v } set { let c = min(newValue, 10); v = c } } }
struct S { @Clamped var n = 50 }
@main struct M { static func main() { var s = S(); print(s.n); s.n = 4; print(s.n) } }
