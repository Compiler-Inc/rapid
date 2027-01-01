import CoreFoundation
import CoreGraphics

func boxed(_ words: [CFString]) -> [Any] {
    var out: [Any] = []
    for w in words { out.append(w) }
    return out
}

func types() -> [Any.Type] { [CFString.self, CGColorSpace.self, CFMutableString.self] }

func name<T>(of value: T) -> String { "\(T.self)" }

func names(_ a: CFString, _ b: CGColorSpace?, _ c: CFMutableString) -> [String] {
    [name(of: a), name(of: b), name(of: c), name(of: [a]), name(of: (a, 1))]
}

struct Pair<A, B> {
    var a: A
    var b: B
}

func pair(_ a: CFString, _ b: CGColorSpace) -> Pair<CFString, CGColorSpace?> { Pair(a: a, b: b) }
