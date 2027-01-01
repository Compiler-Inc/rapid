// The signature of a type with derived members names protocols of the module, which nothing has asked about before.
protocol Unit {
    associatedtype Amount: Comparable & Hashable
    static var symbol: String { get }
    var amount: Amount { get }
}

protocol Priced: Unit where Amount == Int {
    func price() -> Int
}

struct Metre: Unit, Hashable {
    static let symbol = "m"
    let amount: Double
}

struct Ticket: Priced, Hashable {
    static let symbol = "t"
    let amount: Int
    func price() -> Int { amount * 3 }
}

struct Box<U: Unit & Hashable>: Hashable {
    let unit: U
    let count: Int
}

enum Either<L: Priced, R: Unit>: Equatable where R: Equatable, L: Equatable {
    case left(L), right(R)
}

func largest<U: Unit>(_ all: [Box<U>]) -> U.Amount? {
    all.map { $0.unit.amount }.max()
}
