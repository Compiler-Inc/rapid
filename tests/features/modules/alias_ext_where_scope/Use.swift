import typealias KeyKit.EntryMap

func flatten(_ map: EntryMap) -> [String: String] {
    map.plainPairs
}
