struct Entry {
    enum Kind: String {
        case deposit = "in"
        case withdrawal = "out"
    }

    let kind: Kind
    let amount: Double
    var memo: String?

    var signed: Double {
        return kind == .deposit ? amount : -amount
    }
}

struct Ledger {
    let owner: String
    var limit: Double?
    private(set) var entries: [Entry] = []
    private(set) var lowest: Double = 0

    private(set) var balance: Double = 0 {
        didSet {
            if balance < lowest {
                lowest = balance
            }
        }
    }

    init(owner: String, limit: Double? = nil) {
        self.owner = owner
        self.limit = limit
    }

    mutating func post(_ entry: Entry) -> Bool {
        if let limit, balance + entry.signed < -limit {
            return false
        }
        entries.append(entry)
        balance += entry.signed
        return true
    }

    subscript(kind: Entry.Kind) -> [Entry] {
        return entries.filter { $0.kind == kind }
    }
}
