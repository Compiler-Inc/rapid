print(countPaths(rows: 3, columns: 4, blocked: []))
let blocked = countPaths(rows: 3, columns: 4, blocked: [5, 2])
print(blocked.paths, blocked.visits)
for line in outline(["pear", "blackcurrant"], indent: "..") { print(line) }
let next = stepper(start: 7)
print(next(), next(), stepper(start: 1)(), next())
