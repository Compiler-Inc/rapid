func fill(_ tank: inout Tank, by amounts: [Int]) {
    for amount in amounts {
        tank.level += amount
    }
}

func bump(_ number: inout Int) {
    number *= 3
    number -= 1
}

func rename(_ tank: inout Tank, _ names: [String]) {
    for name in names {
        tank.label = name
    }
}
