protocol Offset { var offset: Int { get } }
class Container<Element> {
    let value: Element
    init(_ value: Element) { self.value = value }
    func get() -> Element { value }
}
final class Sample<T>: Container<T>, Offset { var offset: Int { 3 } }
func read<T>(_ input: Container<T> & Offset) -> (T, Int) {
    (input.get(), input.offset)
}
print(read(Sample(9)))
print(read(Sample("x")))
