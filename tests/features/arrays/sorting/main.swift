let players = [
    Player(name: "uma", score: 30, level: 4, ratio: 0.5),
    Player(name: "kai", score: 75, level: -1, ratio: 1.25),
    Player(name: "bo", score: 30, level: 9, ratio: 2),
    Player(name: "ida", score: 12, level: 2, ratio: 3.5),
]
for line in podium(players) { print(line) }
print(players[0].name)
print(descending([3, -8, 41, 0, 41, 7]))
print([9, 1, 5].sorted(), ["pear", "Apple", "fig"].sorted(), [2.5, -1, 0].sorted())
print(bySize(["ccc", "a", "bbb", "dd", "", "aa"]))
print(hand([Card(suit: 2, rank: 3), Card(suit: 1, rank: 12), Card(suit: 2, rank: 1), Card(suit: 1, rank: 4)]))
print(hand([]))
print((0..<40).map { ($0 * 17) % 41 }.sorted())
