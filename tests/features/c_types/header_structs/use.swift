import CoreGraphics
import Foundation

@MainActor var checks = 0

@MainActor func check(_ what: String, _ ok: Bool) {
    checks += 1
    print(ok ? "ok" : "WRONG", checks, what)
}

@MainActor func run() {
    let c = corner(1, 2), f = frame(c), nothing = empty(), t = turn(2), r = span(4, 9), now = moment()
    check("point", c.at.x == 1 && c.at.y == 2)
    check("rect", f.minX == 1 && f.maxX == 4 && f.minY == 2 && f.maxY == 6)
    check("zero", nothing.0.x == 0 && nothing.1.width == 0 && nothing.2.isEmpty && nothing.3.a == 0 && nothing.3.ty == 0)
    check("fields in order", t.a == 0 && t.b == 2 && t.c == -2 && t.d == 0 && t.tx == 5 && t.ty == 7)
    let moved = CGPoint(x: 1, y: 1).applying(t)
    check("applied", moved.x == 3 && moved.y == 9)
    check("range", r.location == 4 && r.length == 9)
    check("time", now.tv_sec == 12 && now.tv_nsec == 34)
    print("checks:", checks)
}
