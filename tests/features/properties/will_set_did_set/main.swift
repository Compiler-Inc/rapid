let journal = Journal()
var tank = Tank(journal: journal, level: 40)
print(journal.lines.count, tank.level)
fill(&tank, by: [25, -10, 300])
print(tank.level)
for line in journal.lines {
    print(line)
}
journal.lines = []
bump(&tank.level)
print(tank.level, journal.lines)
rename(&tank, ["tank", "blue", "blue", "green"])
print(tank.label, tank.changes)
