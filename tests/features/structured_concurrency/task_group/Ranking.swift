func ranking(of players: [String]) async -> [Score] {
    let scores = await withTaskGroup(of: Score.self) { group in
        for (index, player) in players.enumerated() {
            group.addTask {
                await score(of: player, rounds: index + 1)
            }
        }
        var collected: [Score] = []
        for await score in group {
            collected.append(score)
        }
        return collected
    }
    return scores.sorted { $0.points > $1.points }
}

func squareSum(upTo limit: Int) async -> Int {
    await withTaskGroup(of: Int.self, returning: Int.self) { group in
        for n in 1...limit {
            group.addTask { n * n }
        }
        return await group.reduce(-1000, +)
    }
}
