import Darwin
struct Big { var a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8, i = "nine" }
func make(_ n: Int, _ g: Big) -> Big { var b = g; b.d = n; let copy = b; let (q, r) = (b.a, b.i); let t = (name: r, n: q); sync(); return copy }
@main struct M { static func main() { let b = make(40, Big()); print(b.d, b.i) } }
