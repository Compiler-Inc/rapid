protocol Filled {
    associatedtype Wrapped
    init(_ value: Wrapped)
}
extension Optional: Filled {}
func fill<T: Filled>(_ input: T.Wrapped, as type: T.Type) -> T {
    T(input)
}
