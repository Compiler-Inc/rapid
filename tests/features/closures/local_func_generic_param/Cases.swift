func countMatchingPairs<Items: Collection>(
    _ items: Items,
    match: (Items.Index, Items.Index) -> Bool,
    same: (Items.Index, Items.Index) -> Bool
) -> Int where Items.Element: Hashable {
    var total = 0
    for i in items.indices {
        for j in items.indices {
            if match(i, j) && same(i, j) {
                total += 1
            }
        }
    }
    return total
}

public func checkGroups<Groups: Collection>(
    _ groups: Groups
) -> Int where Groups.Element: Collection, Groups.Element.Element: Hashable {
    let flat = groups.flatMap { $0 }
    let ids = zip(0..., groups).flatMap { i, group in group.map { _ in i } }
    func sameGroup(_ lhs: Int, _ rhs: Int) -> Bool {
        return ids[lhs] == ids[rhs]
    }
    return countMatchingPairs(flat, match: sameGroup, same: sameGroup)
}
