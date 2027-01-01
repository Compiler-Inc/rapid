struct Wallet {
    var main: Money
    var pockets: [Money]
    var owner: String

    mutating func collect() {
        for pocket in pockets {
            main += pocket
        }
        pockets[0] -= 5
        pockets[pockets.count - 1] *= 3
    }
}

func fee(_ money: inout Money, _ amount: Int) {
    money -= amount
    money *= 2
}
