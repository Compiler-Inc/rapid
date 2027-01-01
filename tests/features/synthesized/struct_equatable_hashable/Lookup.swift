func sameAddress(_ a: Address, _ b: Address) -> Bool {
    return a == b
}

func firstIndex(of household: Household, in households: [Household]) -> Int {
    for index in households.indices where households[index] == household {
        return index
    }
    return -1
}

func hashesAgree(_ a: Household, _ b: Household) -> Bool {
    return a.hashValue == b.hashValue
}
