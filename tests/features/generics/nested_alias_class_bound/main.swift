class Token {}
class Boxed {}
struct Counter {
    typealias Marker = Boxed
    func score<S: Sequence>(_ items: S) -> Int where S.Element: Marker { 1 }
    func score<S: Sequence>(_ items: S) -> Int where S.Element == Token { 2 }
    func total<C: Collection>(_ values: C) -> Int where C.Element == Token {
        self.score(values.dropFirst()) + self.score(values)
    }
}
print(Counter().total([Token()]))
print(Counter().score([Boxed()]))
