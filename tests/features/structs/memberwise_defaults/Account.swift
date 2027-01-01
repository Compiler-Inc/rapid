struct Account {
    let id: Int
    var owner: String = "nobody"
    var balance: Double = 0
    private(set) var log: [String] = []

    init(id: Int, owner: String = "nobody", balance: Double = 0) {
        self.id = id
        self.owner = owner
        self.balance = balance
    }

    mutating func deposit(_ amount: Double) {
        balance += amount
        log.append("in \(amount)")
    }
}

struct Limits {
    var low = 1
    var high = 10
    var span: Int { high - low }
}
