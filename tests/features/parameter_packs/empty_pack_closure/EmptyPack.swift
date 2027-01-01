private func invoke<T, each U>(
    _ lhs: T,
    calling fn: (T, repeat each U) throws -> Bool,
    _ args: repeat each U
) rethrows -> Bool {
    try fn(lhs, repeat each args)
}

private func probe() -> Bool { true }

func runEmptyPackClosure() -> Bool {
    invoke((), calling: { _ in probe() })
}
