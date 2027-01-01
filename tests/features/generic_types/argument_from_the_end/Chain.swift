// The argument of a generic type that only the end of a chain of members decides.
final class Token { let n: Int; init(_ n: Int) { self.n = n } }

struct Box<T: AnyObject> {
    let value: T
    static func cast(_ any: AnyObject) -> Box<T> { Box(value: any as! T) }
    static func hold(_ value: T) -> Box { Box(value: value) }
    func take() -> T { value }
    var it: T { value }
}

func taken(_ t: Token) -> Token { Box.cast(t).take() }
func read(_ t: Token) -> Token { let x: Token = Box.cast(t).it; return x }
func later(_ t: Token) -> Token {
    let x: Token
    x = Box.cast(t).take()
    return x
}
func known(_ t: Token) -> Int { Box.hold(t).take().n }

func fromPointer(_ p: UnsafeRawPointer) -> Token { Unmanaged.fromOpaque(p).takeUnretainedValue() }
func number(_ t: Token) -> Int { t.n }
func asArgument(_ p: UnsafeRawPointer) -> Int { number(Unmanaged.fromOpaque(p).takeUnretainedValue()) }
