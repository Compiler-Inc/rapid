protocol Marker {}
struct Value: Marker {}
struct Wrapper<D: Marker> {
    let ok: Bool
    init(_ x: Bool) { ok = x }
    init<D: Marker>(_ text: String, _ value: D?) {
        switch value {
        case nil: self.init(false)
        case _?: self.init(true)
        }
    }
}
print(Wrapper<Value>("", Value()).ok)
