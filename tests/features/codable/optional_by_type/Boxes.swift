struct Box<T> {
    let value: T
    let size: Int
}

extension Box: Encodable where T == Int? {}

struct Column<C: Collection> where C.Element == String? {
    struct Cell: Codable {
        var text: C.Element
        var row: Int
    }

    var cells: [Cell]

    init(_ texts: C) {
        cells = []
        for text in texts { cells.append(Cell(text: text, row: cells.count)) }
    }
}

struct Sender<Value: Codable> {
    struct Payload: Codable {
        let setter: String
        let value: Value
    }

    enum Reply: Codable {
        case done(Value)
        case later(first: Value, second: Value?)
    }

    let payload: Payload
}
