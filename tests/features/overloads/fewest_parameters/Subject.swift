func a(_ x: Int, _ y: Int = 0, _ z: Int...) -> String { "plain" }
func a<T>(_ x: T, _ y: Int = 0) -> String { "generic" }
func b(_ x: Any) -> String { "any" }
func b(_ x: Int, _ y: Int = 0) -> String { "int default" }
func c(_ x: Int?, _ y: Int) -> String { "two" }
func c(_ x: Int, _ y: Int, _ z: Int = 1) -> String { "three" }
func d(_ x: Any?) -> String { "any?" }
func d(_ x: Int, _ y: String = "", _ z: Bool = true) -> String { "int" }
func e<T>(_ x: T) -> String { "T" }
func e(_ x: Int, file: String = #fileID) -> String { "file" }
func run() {
    let v = 1
    print(a(v), a(1), a(v, 2), a(v, 2, 3))
    print(b(v), b(1), b("x"), b(v, 1))
    print(c(v, 1), c(v, 1, 2), c(nil, 1))
    print(d(v), d(1), d(nil))
    print(e(v), e(1), e("s"))
}
