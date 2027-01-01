func unnamedValues() {
    if case .one(_) = one(1) { print("body of _") }
    if case .one = one(2) { print("body without values") }
    if case .two(let a, _) = two(3) { print("body with", a.id) }
    if case .two(_, let b) = two(5) { print("body with", b.id) }
    if case .counted(7, _) = Shape.counted(7, Tracked(7)) { print("body of a number") }
    if case .one(_) = two(8) { print("wrong") } else { print("else") }
}

func castValues() {
    if case .one(is Special) = Shape.one(Special(1)) { print("special") }
    if case .two(let s as Special, _) = Shape.two(Special(2), Tracked(3)) { print("special", s.id) }
    if case .one(is Special) = Shape.one(Tracked(4)) { print("wrong") } else { print("not special") }
}

func leaveEarly() -> Int {
    guard case .two(let a, _) = two(1) else { return 0 }
    print("got", a.id)
    guard case .one(_) = one(3) else { return 0 }
    print("still", a.id)
    return a.id
}

func genericValues<Value>(_ make: () -> Value) {
    if case .value(_) = Holder.value(make()) { print("body of _") }
    if case .both(let a, _) = Holder.both(make(), make()) { print("body with", type(of: a)) }
    if case .both(_, let b) = Holder.both(make(), make()) { print("body with", type(of: b)) }
}
