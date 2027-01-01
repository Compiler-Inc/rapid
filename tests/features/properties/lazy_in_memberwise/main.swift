for var report in reports() { print(report.title, report.summary, report.pages, report.reveal()) }
var own = Report(title: "d", pages: 1)
print(own.summary, own.pages)
var other = Series(first: "s", all: ["t"])
print(series(), other.all, other.count())
for var hidden in Hidden.made() { print(hidden.next(), hidden.next()) }
print(plain())
