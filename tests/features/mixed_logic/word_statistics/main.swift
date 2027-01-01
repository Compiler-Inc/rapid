let lines = [
    "# a title that is skipped",
    "The rain fell on the roof, and the roof didn't mind.",
    "",
    "Rain again: the river rose!",
]
for line in report(lines) {
    print(line)
}
print(report(["# only", "12 34"]))
