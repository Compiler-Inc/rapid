struct S {
    subscript(_ x: Int, _ y: Any) -> String { "Int Any" }
    subscript<T>(_ x: T, _ y: Int) -> String { "T Int" }
    subscript(k x: Any) -> String { "Any" }
    subscript(k x: Int?) -> String { "Int?" }
}
func run() {
    let s = S(), v = 1
    print(s[v, 2], s[1, 2], s[1, v], s["a", v], s[1, "a"])
    print(s[k: v], s[k: 1], s[k: "a"])
}
