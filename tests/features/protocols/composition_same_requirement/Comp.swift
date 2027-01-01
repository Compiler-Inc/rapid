protocol A { func f() -> String }
protocol B { func f() -> String }
struct S: A, B {
    func f() -> String { "S" }
}
func fab<T: A & B>(_ x: T) -> String { x.f() }
func fany(_ x: any A & B) -> String { x.f() }

protocol DA { func tag() -> String }
protocol DB: DA { func tag() -> String }
protocol DC: DA { func tag() -> String }
protocol DD: DB, DC {}
struct DS: DD {
    func tag() -> String { "DS" }
}
func fd<T: DD>(_ x: T) -> String { x.tag() }
func fdany(_ x: any DD) -> String { x.tag() }
