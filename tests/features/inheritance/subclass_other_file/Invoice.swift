final class Invoice: Document {
    var paid: Bool
    var amounts: [Double]
    var reference: String?
    let priority: Int8

    init(id: Int, amounts: [Double], priority: Int8) {
        self.paid = false
        self.amounts = amounts
        self.priority = priority
        super.init(id: id, title: "invoice")
        title += " \(amounts.count)"
        rating = 4.5
    }

    func pay(reference: String) -> Double {
        self.reference = reference
        paid = true
        draft = false
        var sum = 0.0
        for amount in amounts {
            sum += amount
        }
        return sum
    }

    override func header() -> String {
        return "\(super.header()) \(paid) \(reference ?? "-") \(priority)"
    }
}
