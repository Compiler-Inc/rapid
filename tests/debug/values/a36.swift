struct Big { var a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8, i = "nine" }
func make(_ n: Int) -> Big { var b = Big(); b.d = n; let copy = b; return copy }
@main struct M { static func main() { let b = make(40); print(b.d, b.i) } }
