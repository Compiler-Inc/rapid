struct Sample<Value> {
    let value: Value
    func map<Result>(_ f: (Value) -> Result) -> Sample<Result> {
        Sample<Result>(value: f(value))
    }
}
extension Sample: ExpressibleByUnicodeScalarLiteral where Value == String {
    init(unicodeScalarLiteral v: String) { value = v }
}
extension Sample: ExpressibleByExtendedGraphemeClusterLiteral where Value == String {
    init(extendedGraphemeClusterLiteral v: String) { value = v }
}
extension Sample: ExpressibleByStringLiteral where Value == String {
    init(stringLiteral v: String) { value = "<" + v + ">" }
}

func first<T>(_ a: T, _ b: T) -> T { a }
func delayed<T>(_ a: @autoclosure () -> T, _ b: @autoclosure () -> T) -> T { a() }

let start = Sample(value: 7)
let direct = first("first", start.map { "\($0)!" })
let lazy = delayed("next", start.map { _ in "other" })
let reversed = first(start.map { "\($0)!" }, "last")
print(direct.value, lazy.value, reversed.value)
