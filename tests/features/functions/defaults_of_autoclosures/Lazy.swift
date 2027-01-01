struct Lamp { var watts = 6, name = "lamp" }
final class Token { let n: Int; init(_ n: Int = 3) { self.n = n; print("made", n) }; deinit { print("gone", n) } }
enum Fault: Error { case one }
func risky(_ n: Int) throws -> Int { if n == 1 { throw Fault.one }; return n }

// The default says what T is, and its function gives a closure of that type.
func now<T>(_ x: @autoclosure () -> T = Lamp()) -> String { "\(x()) \(T.self)" }
func later<T>(_ x: @autoclosure @escaping () -> T = Token()) -> () -> T { x }
func first<T>(_ x: @autoclosure () -> [T] = [1, 2]) -> T? { x().first }
func caught<T>(_ x: @autoclosure () throws -> T = try risky(1)) -> String { do { return "\(try x())" } catch { return "caught \(error)" } }
struct Source<T> {
    let get: () -> T
    init(_ g: @escaping @autoclosure () -> T = 12, tag: String = "t") { get = g }
}
