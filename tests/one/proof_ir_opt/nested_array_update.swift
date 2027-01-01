// Query a nested field, then conditionally mutate it. The outer array
// and the inner storage can each be shared independently.
struct Group {
    var members: [Int]
    var active: Bool
    mutating func add(_ value: Int, _ limit: Int) {
        if active && members.count < limit { members.append(value) }
    }
}

@inline(never)
func update(_ groups: inout [Group], _ indices: [Int], _ limit: Int) {
    for i in indices { groups[i].add(i + 1, limit) }
}
let seed = Group(members: [7], active: true)
var groups = [seed, seed, Group(members: [9], active: false)]
let saved = groups
update(&groups, [2, 1, 1, 1, 0], 3)
precondition(groups[0].members == [7, 1])
precondition(groups[1].members == [7, 2, 2])
precondition(groups[2].members == [9])
precondition(saved[0].members == [7] && saved[1].members == [7])
update(&groups, [0, 1, 0], 17)
precondition(groups[0].members == [7, 1, 1, 1])
precondition(groups[1].members == [7, 2, 2, 2])
precondition(seed.members == [7])
