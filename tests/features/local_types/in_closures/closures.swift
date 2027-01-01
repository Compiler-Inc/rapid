protocol Named {
    func name() -> String
}

func inClosure() -> any Named {
    let make = { (n: Int) -> any Named in
        struct Inner: Named {
            var n: Int
            func name() -> String { "closure \(n)" }
        }
        return Inner(n: n)
    }
    return make(1)
}

func inClosureInClosure() -> any Named {
    let make = { () -> any Named in
        let deeper = { () -> any Named in
            struct Inner: Named { func name() -> String { "deeper" } }
            return Inner()
        }
        return deeper()
    }
    return make()
}

func inLocalFunction() -> any Named {
    func inner(_ i: Int) -> any Named {
        struct Inner: Named {
            var i: Int
            func name() -> String { "local function \(i)" }
        }
        return Inner(i: i)
    }
    return inner(5)
}

nonisolated(unsafe) let stored: any Named = {
    struct Inner: Named { func name() -> String { "initial value" } }
    return Inner()
}()

func nested() -> [any Named] {
    struct Outer: Named {
        enum Kind: Int { case a = 3, b }
        class Deep: Named {
            var kind = Kind.b
            func name() -> String { "deep \(kind.rawValue)" }
        }
        var deep = Deep()
        var kinds: [Kind] = [.a]
        func name() -> String { "outer \(kinds.map { $0.rawValue }) \(deep.name())" }
        func inMethod() -> any Named {
            struct Innermost: Named {
                var from: Outer
                func name() -> String { "innermost of \(from.name())" }
            }
            return Innermost(from: self)
        }
    }
    let outer = Outer()
    return [outer, outer.deep, outer.inMethod()]
}

func holding() -> String {
    struct In { var b = 1 }
    struct Out {
        var one: In
        var list: [In]
        var maybe: In?
        var change: (In) -> In
        var pair: (In, x: Int)
    }
    let out = Out(one: In(), list: [In(b: 2)], maybe: nil, change: { In(b: $0.b + 1) }, pair: (In(b: 7), 8))
    return "\(out.one.b) \(out.list[0].b) \(out.maybe == nil) \(out.change(out.one).b) \(out.pair.0.b)"
}
