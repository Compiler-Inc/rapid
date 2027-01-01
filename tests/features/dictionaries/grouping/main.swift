let players = [Player(team: "a", points: 1), Player(team: "b", points: 5), Player(team: "a", points: 2)]
print(byTeam(players)["a"]!.map { $0.points }, points(players).sorted { $0.key < $1.key })
print(byLength(["one", "four", "two"])[3]!, byLength([]).isEmpty)
print(byEnd(["ab", "cb", ""])["b"]!, byEnd(["ab", ""])[nil]!)
