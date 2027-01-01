func height(_ kite: Kite) -> Int {
    weak let seen = kite
    return seen?.height ?? 0
}

func setInside(_ kite: Kite) -> Int {
    weak var seen: Kite?
    now { seen = kite }
    return now { seen?.height ?? -1 }
}

func later(_ kite: Kite) -> () -> Int {
    weak var seen = kite
    let look = { seen?.height ?? -1 }
    print("first", look())
    seen = nil
    return look
}

func unownedLater(_ kite: Kite) -> () -> Int {
    unowned var one = kite
    let look = { one.height }
    one = kite
    return look
}

func untilGone(_ holder: Holder) -> () -> Bool {
    weak var seen = holder.kite
    return { seen != nil }
}
