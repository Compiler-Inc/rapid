public struct Reader {
    final class Storage { let number = 17 }
    let storage = Storage()
    let transform: (Int) -> Int
    var result = 0

    @inline(never)
    public mutating func read() {
        result = transform(storage.number)
    }
}
var reader = Reader(transform: { $0 + 1 })
reader.read()
print(reader.result)
