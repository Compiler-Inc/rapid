final class Stamp {
    let id: Int
    init(id: Int) { self.id = id }
}

private struct Pass {
    var stamp: Stamp
    var label: String
}

private func show(_ pass: Pass?) {
    if let p = pass { print(p.label, p.stamp.id) }
}

private func showOrTell(_ pass: Pass?) {
    if let p = pass { print(p.label, p.stamp.id) } else { print("no pass") }
}

private func label(_ pass: Pass?) -> String {
    if let p = pass { return p.label }
    return "none"
}

private func labelElse(_ pass: Pass?) -> String {
    if let p = pass { return p.label } else { return "none" }
}

private func stampId(_ pass: Pass?) -> Int {
    if let p = pass { return p.stamp.id }
    return 0
}

func usePass(_ stamp: Stamp, _ text: String) {
    let pass = Pass(stamp: stamp, label: text)
    show(pass)
    showOrTell(pass)
    print(label(pass), labelElse(pass), stampId(pass))
    show(pass)
}

func useNoPass() {
    let pass: Pass? = nil
    show(pass)
    showOrTell(pass)
    print(label(pass), labelElse(pass), stampId(pass))
}
