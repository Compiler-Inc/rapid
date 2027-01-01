struct Money: Codable, Hashable { var amount: Int; var unit: String }
@main struct M { static func main() { let a = Money(amount: 1, unit: "E"), b = Money(amount: 1, unit: "E"); let set: Set<Money> = [a, b]; print(set.count, a == b) } }
