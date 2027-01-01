import Darwin
final class Peer { let tag: String
init(_ t: String) { tag = t } }
@main struct M { static func main() { let a = Peer("a"); weak var w = a; unowned let u = a; let t = u.tag; sync(); print(w?.tag ?? "-", t); let f: (Int) -> Int = { $0 + 1 }; let ty: Any.Type = Int.self; let o: AnyObject = a; sync(); print(f(1), ty, o === a) } }
