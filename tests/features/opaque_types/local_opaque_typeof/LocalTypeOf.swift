protocol Kind {}
struct Alpha: Kind {}

extension Kind where Self == Alpha {
    static func alpha() -> Alpha { Alpha() }
}

func runLocalOpaqueTypeOf() -> Bool {
    let value: some Kind = .alpha()
    return type(of: value) == Alpha.self
}
