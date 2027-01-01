extension Collection {
    func appended<S: Sequence>(_ suffix: S) -> [Element] where S.Element == Element {
        var values = Array(self)
        values += suffix
        return values
    }
}

print([1, 2].appended([3, 4].dropFirst()))
print(["a"].appended(["b", "c"].reversed()))
