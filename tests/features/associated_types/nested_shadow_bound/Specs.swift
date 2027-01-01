protocol FlagSpec {
    associatedtype Flags: OptionSet
}

protocol QualifiedFlagSpec {
    associatedtype Flags: Swift.OptionSet
}

protocol ExtendedFlagSpec: OptionSet {}

struct FlagRunner<S: FlagSpec> {
    static func combined(_ a: S.Flags, _ b: S.Flags) -> S.Flags {
        typealias F = S.Flags
        return F.union(a)(b)
    }
}

struct QualifiedFlagRunner<S: QualifiedFlagSpec> {
    static func combined(_ a: S.Flags, _ b: S.Flags) -> S.Flags {
        a.union(b)
    }
}

struct ExtendedFlagRunner<F: ExtendedFlagSpec> {
    static func combined(_ a: F, _ b: F) -> F {
        a.union(b)
    }
}
