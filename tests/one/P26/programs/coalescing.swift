// `??` with both kinds of right side, chained, with a throwing right side, and with values that count references.

enum Problem: Error { case missing(String) }

final class Token {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { print("token \(id) gone") }
}

func number(_ text: String) -> Int? { Int(text) }
func fallback(_ n: Int) -> Int { print("fallback \(n)"); return n }
func required(_ name: String) throws -> Int { throw Problem.missing(name) }

func plain() {
    print(number("4") ?? fallback(1), number("x") ?? fallback(2))
    let first: Int? = nil, second: Int? = 7
    print(first ?? second ?? fallback(3))
    let joined: Int? = first ?? second
    print(joined as Any, (first ?? nil) as Any)
    let text: String? = nil
    print(text ?? "no text", text?.count ?? -1)
}

func throwing(_ value: Int?) {
    do { print("have", try value ?? required("value")) } catch { print("caught", error) }
}

func references() {
    let none: Token? = nil, some: Token? = Token(1)
    let a = none ?? Token(2), b = some ?? Token(3)
    print(a.id, b.id, a === b)
}

func generic<T>(_ value: T?, _ other: @autoclosure () -> T) -> T { value ?? other() }

plain()
throwing(5)
throwing(nil)
references()
print(generic(nil, "other"), generic([1, 2], []), generic(nil as Double?, 1.5))
