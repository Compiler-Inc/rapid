extension Wallet {
    func canSpend(_ amount: Int) -> Bool {
        return amount > 0 && amount <= cents
    }

    func summary() -> String {
        return "\(holder)=\(cents)"
    }

    func mix(a: Int8, b: Double, c: String, d: Bool, e: Int, f: Double, g: String?) -> String {
        return "\(cents) \(a) \(b) \(c) \(d) \(e) \(f) \(g ?? "nil")"
    }
}

func goShopping(_ wallet: Wallet) -> Int {
    var bought = 0
    if wallet.spend(250, on: "bread") { bought += 1 }
    if wallet.spend(9000, on: "a bicycle") { bought += 1 }
    if wallet.add(300).add(45).spend(500, on: "tea") { bought += 1 }
    return bought
}
