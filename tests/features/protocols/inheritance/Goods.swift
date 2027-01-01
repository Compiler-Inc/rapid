protocol Titled {
    var title: String { get }
}

protocol Priced: Titled {
    var price: Double { get }
    func total(for count: Int) -> Double
}

protocol Taxed: Priced {
    var taxPercent: Int { get }
}

struct Pencil: Taxed {
    let hardness: Int8
    let title: String
    let price: Double
    let taxPercent: Int

    func total(for count: Int) -> Double {
        return price * Double(count)
    }
}

struct Ticket: Priced {
    let title: String
    let seat: Int?
    var price: Double { return seat == nil ? 8 : 12.5 }

    func total(for count: Int) -> Double {
        return price * Double(count) + 1
    }
}
