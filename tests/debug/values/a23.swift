class Base { var n = 1 { willSet { let o = n; print("will", o, newValue) } didSet { print("did", oldValue) } }; lazy var big: [Int] = { let k = 3; return Array(0..<k) }() }
final class Sub: Base { override var n: Int { get { super.n } set { let half = newValue / 2; super.n = half } } }
@main struct M { static func main() { let s = Sub(); s.n = 8; print(s.n, s.big) } }
