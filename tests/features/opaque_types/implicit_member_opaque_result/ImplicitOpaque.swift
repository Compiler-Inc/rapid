protocol Source {
    var tag: Int { get }
}

struct ConcreteSource: Source {
    var tag: Int
}

extension Source where Self == ConcreteSource {
    static var defaultSource: some Source { ConcreteSource(tag: 42) }
}

private func readTag(_ s: some Source) -> Int { s.tag }

func runImplicitMemberOpaqueResult() -> Int {
    readTag(.defaultSource)
}
