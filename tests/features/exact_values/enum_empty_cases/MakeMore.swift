func text(_ n: Int) -> Text {
    if n == 1 { return .blank }
    if n == 2 { return .secret }
    if n == 3 { return .broken }
    return .value("a text that is long enough to need memory")
}

func choice(_ n: Int) -> Choice {
    if n == 1 { return .later }
    if n == 2 { return .never }
    if n == 3 { return .unasked }
    return .value(true)
}

func list(_ n: Int) -> List {
    if n == 1 { return .unknown }
    if n == 2 { return .hidden }
    return .value([4, 5])
}
