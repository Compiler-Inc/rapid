protocol Named {
    func name() -> String
}

struct Shelf {
    var count: Int
    var seen: [any Named] = []

    init(count: Int) {
        struct FromInit: Named {
            var count: Int
            func name() -> String { "init \(count)" }
        }
        self.count = count
        seen.append(FromInit(count: count))
    }

    func method() -> any Named {
        struct Label: Named {
            var count: Int
            var note = "m"
            func name() -> String { "method \(count) \(note)" }
        }
        return Label(count: count)
    }

    static func made(at place: Int, _ others: [String]) -> any Named {
        struct Label: Named {
            let place: Int
            let others: [String]
            func name() -> String { "static \(place) \(others)" }
        }
        return Label(place: place, others: others)
    }

    var label: any Named {
        get {
            struct Label: Named {
                let half: Double
                func name() -> String { "getter \(half)" }
            }
            return Label(half: Double(count) / 2)
        }
        set {
            struct Label: Named {
                let was: String
                func name() -> String { "setter of \(was)" }
            }
            seen.append(Label(was: newValue.name()))
        }
    }

    subscript(i: Int, by step: Int) -> any Named {
        struct Label: Named {
            let at: (Int, Int)
            func name() -> String { "subscript \(at)" }
        }
        return Label(at: (i, step))
    }

    static func + (a: Shelf, b: Shelf) -> any Named {
        struct Sum: Named {
            let total: Int
            func name() -> String { "sum \(total)" }
        }
        return Sum(total: a.count + b.count)
    }
}

extension Shelf {
    func extended() -> any Named {
        struct Label: Named {
            let shelf: Shelf
            func name() -> String { "extension \(shelf.count)" }
        }
        return Label(shelf: self)
    }
}

extension Int {
    func doubled() -> any Named {
        struct Twice: Named {
            let value: Int
            func name() -> String { "twice \(value * 2)" }
        }
        return Twice(value: self)
    }
}

/// The same name twice in one function: two types.
func either(_ first: Bool) -> any Named {
    if first {
        struct Side: Named {
            var number = 1
            func name() -> String { "first \(number)" }
        }
        return Side()
    } else {
        struct Side: Named {
            var text = "x"
            func name() -> String { "second \(text)" }
        }
        return Side()
    }
}

private func hidden() -> any Named {
    struct Label: Named {
        func name() -> String { "hidden" }
    }
    return Label()
}

func shown() -> any Named { hidden() }

func rounds() -> [any Named] {
    var out: [any Named] = []
    for i in 0..<3 {
        struct Round: Named {
            let i: Int
            func name() -> String { "round \(i)" }
        }
        out.append(Round(i: i))
    }
    return out
}
