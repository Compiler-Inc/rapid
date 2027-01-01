func useGroups(_ a: [Set<Int>]) -> String { "\(Groups(a).count()) \(groups(Groups(a))) \(total(a)) \(primary(a))" }
func useKeyed() -> Int { keyed(Keyed(3)) }
func useAliases() -> Int { distinct([1, 1, 2]) + first("a", 1) }
func useMembers() -> String { "\(both(Pair([1, 2], [3]))) \(unique(Unique([1, 1]))) \(uniqueRows(Unique([[1], [1], [2]])))" }
