for score in await ranking(of: ["mia", "jonathan", "li", "petra"]) {
    print(score.player, score.points, score.bonus ?? -1)
}
print(await ranking(of: []).count)
print(await squareSum(upTo: 12))
