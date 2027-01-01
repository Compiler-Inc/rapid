final class Peer { let tag: String; init(_ t: String) { tag = t } }
@main struct M { static func main() { let a = Peer("a"); weak var w = a; unowned let u = a; let t = u.tag; print(w?.tag ?? "-", t) } }
