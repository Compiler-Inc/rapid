private final class R { let n: String; init(_ n: String) { self.n = n; print("+\(n)") }; deinit { print("-\(n)") }; func go() { print("go") } }
private enum E { case a((R, R), R), b(R, (R, Int), R), c, d(R, R), s((R, R)) }
private func e(_ i: Int) -> E { switch i { case 0: return .a((R("1"), R("2")), R("3")); case 1: return .b(R("4"), (R("5"), 6), R("7")); case 2: return .d(R("8"), R("9")); case 3: return .s((R("s"), R("t"))); default: return .c } }
private indirect enum I { case a((R, R), R), z }
private func i() -> I { .a((R("1"), R("2")), R("3")) }
private enum G<T> { case a((T, R), T), z }
private func g<T>(_ t: T, _ u: T) -> G<T> { .a((t, R("k")), u) }
private func on() -> ((R, R), R)? { ((R("1"), R("2")), R("3")) }

func payloads() {
    print("# 1"); if case .a(_, let x) = e(0) { x.go() }
    print("# 2"); if case .b(_, _, _) = e(1) { print("in") }
    print("# 3"); if case .b = e(1) { print("in") }
    print("# 4"); if case .b(let x, _, _) = e(1) { x.go() }
    print("# 5"); if case .a((_, _), _) = e(0) { print("in") }
    print("# 6"); if case .a(_, _) = e(0) { print("in") }
    print("# 7"); if case .d(_, let x) = e(2) { x.go() }
    print("# 8"); if case .d(let x, _) = e(2) { x.go() }
    print("# 9"); if case .d = e(2) { print("in") }
    print("# 10"); if case .d(_, _) = e(2) { print("in") }
    print("# 11"); if case .d = e(0) { print("in") } else { print("out") }
    print("# 12"); if case .s = e(3) { print("in") }
    print("# 13"); if case .s(_) = e(3) { print("in") }
    print("# 14"); if case .s((_, let x)) = e(3) { x.go() }
    print("# 15"); if case .s((let x, _)) = e(3) { x.go() }
    print("# 16"); if case .a = i() { print("in") }
    print("# 17"); if case .a((_, let x), _) = i() { x.go() }
    print("# 18"); if case .a((let x, _), _) = i() { x.go() }
    print("# 19"); if case .a = g(R("x"), R("y")) { print("in") }
    print("# 20"); if case .a((_, let x), _) = g(R("x"), R("y")) { x.go() }
    print("# 21"); if case .a((let x, _), _) = g(R("x"), R("y")) { x.go() }
    print("# 22"); if case .some = on() { print("in") }
    print("# 29"); if case .a(let x) = e(0) { x.1.go() }
    print("# 30"); if case .b(_, (let x, _), _) = e(1) { x.go() }
    print("# 31"); switch e(0) { case .a(_, let x): x.go(); default: break }
    print("# 32"); switch e(1) { case .b(_, _, let x): x.go(); default: break }
    print("# 33"); switch e(1) { case .b(_, (let x, _), _): x.go(); default: break }
    print("# 34"); switch e(0) { case .a: print("in"); default: break }
    print("# 35"); switch g(R("x"), R("y")) { case .a((_, let x), _): x.go(); default: break }
    print("# 36"); switch i() { case .a((_, let x), _): x.go(); default: break }
}
