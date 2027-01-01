let win = Container<PlainRecord>.Window(storage: [
    SummableRecord(summary: Score(total: 2)),
    SummableRecord(summary: Score(total: 4)),
    SummableRecord(summary: Score(total: 8))
])
print(win.headSummary(2).total)
print(win.tailSummary(2).total)
