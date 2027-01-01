protocol Part {
    associatedtype Storage
    init(raw: Storage)
}
extension Part {
    static func factory(_ map: @escaping (Self) -> Self) -> (Storage) -> Self {
        typealias Value = Self
        return { x in
            func assemble(_ input: Storage) -> Value {
                let item = Value(raw: input)
                return map(item)
            }
            return assemble(x)
        }
    }
}
struct Entry: Part { let raw: Int }
let convert = Entry.factory { Entry(raw: $0.raw + 2) }
print(convert(3).raw)
