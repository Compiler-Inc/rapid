struct Broken: Error {}

func shorthand() -> String {
    let store = Store(Settings())
    store.update { $0.name = "first" }
    store.update { $0.name += "!" }
    store.update { $0.tags.append("a"); $0.tags.append("b"); $0.tags[0] += "x" }
    store.update { $0.size.width *= 4 }
    store.update { $0.area = 30 }
    store.update { $0.limits["low", default: 5] -= 2 }
    store.update { $0.parent = $0.size; $0.parent?.height = 7 }
    let s = store.state
    return "\(s.name) \(s.tags) \(s.size.width) \(s.limits) \(s.parent?.height ?? 0)"
}

func named() throws -> String {
    let store = Store(Settings())
    store.update { settings in
        settings.name = "named"
        swap(&settings.size.width, &settings.size.height)
    }
    store.update { (settings: inout Settings) in settings.tags = [settings.name] }
    let count = store.take { settings, n -> Int in
        settings.size.height += Double(n) + 10
        return settings.tags.count
    }
    store.updater { $0.tags += ["later"] }
    let text = "\(store.state.name) \(store.state.size) \(count) \(store.state.tags)"
    do {
        try store.take { settings, _ in
            settings.name = "half"
            throw Broken()
        }
    } catch {
        store.update { $0.reset() }
    }
    return text + " " + store.state.name
}

func collected() -> String {
    let sum = [3, 4, 5].reduce(into: Size(width: 0, height: 1)) { $0.width += Double($1); $0.height *= Double($1) }
    let split = ["ant", "bee", "cow", "bat"].reduce(into: (short: [String](), other: 0)) {
        if $1.hasPrefix("b") { $0.short.append($1) } else { $0.other += $1.count }
    }
    var sizes = [Size(), Size(width: 3, height: 3)]
    sizes.each { $0.height = $0.width + 1 }
    var outer = Settings()
    let change: (inout Settings) -> Void = { s in
        let inner = { (t: inout Size) in t.width = 9 }
        inner(&s.size)
        s.name = "outer"
    }
    change(&outer)
    return "\(sum) \(split) \(sizes.map { $0.height }) \(outer.size.width) \(outer.name)"
}

func written() -> String {
    let twice = { (n: inout Int, by: Int) in n *= by; n *= by }
    let run = { (work: () -> Int) in work() + 1 }
    let later = { (work: @escaping () -> Int) -> () -> Int in { work() * 2 } }
    var n = 3
    twice(&n, 2)
    return "\(n) \(run { n }) \(later { n }())"
}
