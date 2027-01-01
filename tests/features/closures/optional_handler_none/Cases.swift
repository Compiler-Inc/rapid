typealias Callback = (Int) -> Void

func runOptional(_ callback: Callback? = .none) -> Bool {
    guard let callback else { return false }
    callback(3)
    return true
}

func runExplicit() -> String {
    var seen = 0
    let a = runOptional()
    let b = runOptional(.none)
    let c = runOptional(nil)
    let d = runOptional { seen = $0 }
    let optSome: ((Int) -> Int?)? = Optional.some
    let e = optSome?(4) ?? -1
    return "\(a),\(b),\(c),\(d),\(seen),\(e)"
}
