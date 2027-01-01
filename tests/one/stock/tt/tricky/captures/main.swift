func now(_ f: () -> Int) -> Int { f() }
func later(_ f: @escaping () -> Int) -> Int { f() }
func mixed() -> Int {
    var a = 1, b = 2, c = 3
    let r = now {
        b += 1
        c += 1
        return later { a += 1; return a } + b
    }
    func both() -> Int { c += 1; return a + c }
    return r + now(both) + later(both) + now { both() } + c
}
final class Box { var n = 1 }
func lists(_ x: Box, _ y: Box, _ arr: [Box]) -> [() -> Int] {
    return [
        { [ /* keep, */ weak x ] in x?.n ?? 0 },
        { [weak /* a, b */ y] in y?.n ?? 0 },
        { [weak
           x, unowned(unsafe) y] in (x?.n ?? 0) + y.n },
        { [unowned	x, z = arr[0], weak w = arr[1]] in x.n + z.n + (w?.n ?? 0) },
        { [weakest = x, unownedBox = y] in weakest.n + unownedBox.n },
        { [ // weak x,
            x] in x.n },
        { [unowned(safe) x] in x.n },
    ]
}
let b = Box()
print(mixed(), lists(b, b, [b, b]).map { $0() })
