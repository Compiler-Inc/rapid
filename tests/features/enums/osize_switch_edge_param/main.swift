enum FTag { case num(Int); case alt(Int); case none }

func run() {
    var acc: Int = 1
    var x: Int = 9
    let y: Int = -8
    var cond: Bool = ((((((-3) * (4))) < (21))) && (((((8) - (y))) < (y))))
    var wi0 = 0
    while wi0 < 5 { acc = (acc + wi0 * 2 + (x % 7)) % 1009; wi0 += 1 }
    var wi1 = 0
    while wi1 < 6 { acc = (acc + wi1 * 2 + (x % 7)) % 1009; wi1 += 1 }
    acc = acc % 1009
    x = x % 503
    acc = (acc + (((0) * (4)))) % 1009
    cond = ((acc) > (acc))
    var tg: FTag = .none
    if cond { tg = .num(x % 50) } else { tg = .alt(y % 50) }
    switch tg {
    case .num(let v): acc = (acc + v) % 1009
    case .alt(let v): acc = (acc - v) % 1009
    case .none: acc = (acc + 7) % 1009
    }
    let fn = { (z: Int) -> Int in return (z * 4 + 1) % 1009 }
    acc = (acc + fn(x % 41)) % 1009
    print("\(acc)|\(x)|\(cond)")
}

run()
