import Foundation

struct NilTag: ExpressibleByNilLiteral {
    let value: Int
    init(nilLiteral: ()) { value = 77 }
}

final class GenRegex<T>: NSRegularExpression {}

func genNil<T: ExpressibleByNilLiteral>(_ x: T = nil) -> T { x }
func genNilForward<A, U: ExpressibleByNilLiteral>(_ a: A) -> U { genNil() }

func genLine<T: ExpressibleByIntegerLiteral>(_ line: T = #line) -> T { line }
func genLineForward<A, U: ExpressibleByIntegerLiteral>(_ a: A) -> U { genLine() }

func genFunc<T: ExpressibleByStringLiteral>(_ fn: T = #function) -> T { fn }
func genFuncForward<A, U: ExpressibleByStringLiteral>(_ a: A) -> U { genFunc() }

func genAutoMagic<T>(
    _ x: T,
    _ line: @autoclosure () -> Int = #line,
    _ fn: @autoclosure () -> String = #function
) -> String {
    "\(x):\(line()):\(fn())"
}

func genDso<T>(_ x: T, _ handle: UnsafeRawPointer = #dsohandle) -> Bool {
    Int(bitPattern: handle) != 0
}

struct Holder<T> {
    let value: T
    func tag<U>(
        _ other: U,
        _ items: [U] = [],
        _ note: @autoclosure () -> String = #function,
        _ line: @autoclosure () -> Int = #line
    ) -> String {
        "\(value):\(other):\(items.count):\(note()):\(line())"
    }
}

func sameFileCalls() -> [String] {
    let base = #line
    let n1: NilTag = genNil()
    let n2: NilTag = genNilForward("x")
    let l1: Int = genLine()
    let l2: Int = genLineForward("x")
    let f1: String = genFunc()
    let f2: String = genFuncForward("x")
    let a1 = genAutoMagic(3)
    let regex = try! GenRegex<Int>(pattern: "ab+")
    return [
        "\(n1.value) \(n2.value)",
        "\(l1 - base) \(l2 > 0)",
        "\(f1) \(f2)",
        "\(a1) \(genDso(1))",
        "\(regex.pattern) \(regex.options.rawValue)",
    ]
}
