struct Address {
    var street: String
    var number: Int16
}

struct Employee {
    var name: String
    var active: Bool
    var salary: Double
    var address: Address
    var tags: [String]

    mutating func raise(by percent: Double) {
        salary += salary * percent / 100
    }
}

func raiseAll(_ staff: inout [Employee], by percent: Double) {
    for index in staff.indices where staff[index].active {
        staff[index].raise(by: percent)
    }
}
