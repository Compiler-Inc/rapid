/* Module selector (SE-0491) with a shadowing type and nested extension base shadowing. */

struct Swift {
    var marker: Int
}

extension Swift::String {
    func selTag() -> Int { count + 1 }
}

func useModuleSelector(_ s: Swift::String) -> Int {
    let local = Swift(marker: 3)
    return s.selTag() + local.marker
}

struct Outer {
    struct Inner {
        var value: Int
        private struct Outer {
            var hidden: Int
        }
        func hiddenPlus() -> Int { Outer(hidden: 2).hidden + value }
    }
}

extension Outer.Inner {
    func doubled() -> Int { value * 2 }
}
