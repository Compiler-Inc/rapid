let runners = [Runner(name: "ada", score: 41), Runner(name: "bo", score: 17)]
let swimmers = [Swimmer(lane: 6, score: 200), Swimmer(lane: -2, score: 5)]
print(compareTeams(runners, swimmers))
print(largest(["fig", "pear", "apple"], startingAt: "banana"))
print(largest([-2.5, -0.5, -9], startingAt: -4))
print(position(of: "pear", in: ["fig", "pear"]), position(of: 8, in: [1, 2, 3]))
swimmers[1].score = 90
print(totalScore(swimmers, rounds: 0), totalScore([Runner](), rounds: 5))
