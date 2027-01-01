// Private generic operator in another file must not block or witness synthesis elsewhere.
private func == <T>(lhs: T, rhs: T) -> Bool { true }
