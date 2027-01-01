func name<T>(_ value: T) -> String { "\(T.self)" }

/// The same join among the elements of a literal, behind ?? and inside a box.
func places(_ s: @escaping @Sendable () -> Void, _ p: @escaping () -> Void, _ t: @escaping () throws -> Void,
            _ noS: (@Sendable () -> Void)?, _ aP: (() -> Void)?) {
    print(name([s, p]), name([p, s]), name([s, t]), name(["a": s, "b": p]))
    print(name([[s], [p]]), name([s, { print("literal") }]))
    for f in [s, { print("literal") }, p] { f() }
    let one = noS ?? p, two = aP ?? s, three = noS ?? aP, four = noS ?? s, five = noS ?? { print("instead") }
    print(name(one), name(two), name(three), name(four), name(five))
    one(); two(); three?(); four(); five()
    let box: Any = noS ?? p, chosen: Any = noS == nil ? s : p, held: Any? = noS == nil ? s : p
    print(type(of: box), type(of: chosen), type(of: held!), box is @Sendable () -> Void)
}
