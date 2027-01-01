func run<M: Moving>(_ start: M) -> Int {
    var mover = start
    mover.step(by: 10)
    return mover.position()
}

var moving: any Moving = Walker(place: 1, weight: 2.5)
moving.step(by: 4)
print(moving.position(), moving.scaled(3, true), moving.scaled(3, false))
print(moving.named("walker", 2), moving.boxed(Box(a: 1, b: 2, c: 3, d: 4, e: 5), 6))
print(run(Walker(place: 7, weight: 0)))
print((moving as Any) is any Moving, (Walker(place: 9, weight: 1) as Any as? any Moving)?.position() ?? -1)
