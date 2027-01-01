var match = Timeline()
print(match.latest == nil, match.lines(after: 0))
match.add(Goal(minute: 52, scorer: "vera", own: false))
match.add(Weather(minute: 8, wind: (1.5, -2.25, 30), note: "gusts from the west side"))
match.add(Whistle(minute: 90))
let half = match
match.add(Goal(minute: 31, scorer: "tom", own: true))
for line in match.lines(after: 0) {
    print(line)
}
print(half.lines(after: 10))
print(match.latest?.text() ?? "none", half.latest?.text() ?? "none")
