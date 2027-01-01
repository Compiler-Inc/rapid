func check<Key: Hashable>(_ key: Key, _ same: Key, _ other: Key) {
    var actual = Hasher()
    var expected = actual
    key.hash(into: &actual)
    expected.combine(key.hashValue)
    print(actual.finalize() == expected.finalize(), key == same, Set([key, same, other]).count)
}

check(Revision(7, "old"), Revision(7, "changed"), Revision(8, "new"))
let stamp = Stamp()
check(stamp, stamp, Stamp())
