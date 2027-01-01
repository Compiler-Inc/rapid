func save(_ f: @escaping () -> ()) {}
func touch(_ n: Node) {}
func die() -> Never { die() }
struct E: Error {}
class Node {
    func hold() {
        save { [weak self] in
            guard let self else { return }
            touch(self)
        }
    }
    func plain() {
        save { touch(self) }
    }
}




func switched(_ b: Bool, _ x: Int, _ e: E) throws -> Int? {
    return switch b {
    case true: x
    case false: throw e
    }
}
func stops(_ x: Int) -> Int { die() }
func leaves(_ a: Bool) {
    block: do {
        if a { break block }
    }
    check: if a { break check }
}
func starts(_ a: Int?) -> Int? {
    var p: (Int?, Int?)
    return a
}
func reused(_ a: Int?, _ b: Int?) -> Int {
    if let a { return a }
    guard let b else { die() }
    return b
}
