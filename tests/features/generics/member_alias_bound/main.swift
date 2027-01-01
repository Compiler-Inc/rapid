protocol Readable {
    func read() -> Int
}
protocol Writeable {
    init(from value: Int) throws
}
protocol Codec: Readable, Writeable {}
struct Sample: Codec {
    let value: Int
    func read() -> Int { value }
    init(from value: Int) throws { self.value = value }
}
struct Stream {
    typealias Format = Codec
    func write(_ input: some Format) -> Int {
        input.read()
    }
    func read<T: Format>(_ type: T.Type) throws -> T {
        try T(from: 42)
    }
}
let stream = Stream()
print(stream.write(try! stream.read(Sample.self)))
