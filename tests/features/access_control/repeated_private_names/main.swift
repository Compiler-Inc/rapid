let report = MetricReport()
report.add("rope", 4)
report.add("sail", -10)
for line in report.lines() { print(line) }
for line in imperialLines([8, 21], after: report) { print(line) }
report.add("mast", 1)
print(report.lines().count, imperialLines([], after: report))
