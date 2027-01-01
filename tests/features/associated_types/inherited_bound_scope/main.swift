protocol Source {
    associatedtype Value
}
protocol Reader<Input> {
    associatedtype Input
    func read(_ value: Input) -> Int
}
struct Adapter<T: Source, R: Reader<T.Value>> {
    typealias Element = T.Value
    struct Nested: Reader {
        typealias T = Element
        let reader: R
        func read(_ value: T) -> Int { reader.read(value) + 1 }
    }
    func apply(_ reader: R, to value: Element) -> Int {
        Nested(reader: reader).read(value)
    }
}

struct Row: Source { typealias Value = Int }
struct Number: Reader {
    func read(_ value: Int) -> Int { value * 2 }
}
print(Adapter<Row, Number>().apply(Number(), to: 4))
