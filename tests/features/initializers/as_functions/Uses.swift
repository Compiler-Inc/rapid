func tokens(_ ids: [Int]) -> [Token] { return ids.map(Token.init) }

func token() -> Token {
    let make = Token.init(_:)
    return make(1)
}

func positive(_ ids: [Int]) -> [Token] { return ids.compactMap(Token.init(positive:)) }

func limited(_ ids: [Int]) throws -> [Token] { return try ids.map(Token.init(limited:)) }

func records(_ ids: [Int]) -> [Record] { return ids.map(Record.init(_:)) }

func made(_ ids: [Int], by type: Record.Type) -> [Record] { return ids.map(type.init(required:)) }

func holders(_ ids: [Int]) -> [Holder<Int>] { return ids.map(Holder.init) }

func modes(_ names: [String]) -> [Mode] { return names.compactMap(Mode.init(rawValue:)) }

func scaled<S: Scaled>(_ ids: [Int], _ type: S.Type) -> [S] { return ids.map(S.init(scaling:)) }

func optionals(_ ids: [Int]) -> [Int?] { return ids.map(Optional.init) }

func numbers(_ texts: [String]) -> [Int] { return texts.compactMap(Int.init) }

func texts(_ ids: [Int]) -> [String] { return ids.map(String.init) }

func described(_ ids: [Int]) -> [String] { return ids.map(String.init(describing:)) }

func parts(_ line: String) -> [String] { return line.split(separator: ",").map(String.init) }

func lists(_ ids: Set<Int>) -> [[Int]] { return [ids].map(Array.init) }

func same<T>(_ value: T) -> T { return value }

func unchanged(_ ids: [Int]) -> [Int] { return ids.map(same) }

func size(of text: String) -> Int { return text.count }

struct Table {
    let ids: [String: Int]

    func id(named name: String) -> Int? { return ids[name] }
    func ids(_ names: [String]) -> [Int] { return names.compactMap(id(named:)) }
    func own(_ names: [String]) -> [Int] { return names.compactMap(self.id(named:)) }
    static func length(of text: String) -> Int { return text.count }
}

func sizes(_ texts: [String]) -> [Int] { return texts.map(size(of:)) + texts.map(Table.length(of:)) }

func found(_ names: [String], in table: Table) -> [Int] { return names.compactMap(table.id(named:)) }
