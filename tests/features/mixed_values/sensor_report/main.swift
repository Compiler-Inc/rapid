let bytes: [UInt8] = [
    1, 5, 200, 10,
    1, 250, 11, 246,
    9, 9, 9, 9,
    2, 0, 0, 253,
    1, 7, 20, 128,
    1, 8, 10, 100,
    1, 2,
]
var report = SampleReport(decode(bytes))
for sample in report.samples {
    print(text(sample))
}
print(report.skipped, report.peak)
if let range = report.range {
    print(range.low, range.high)
}
print(report.count(.good), report.count(.fair), report.count(.poor), report.count(nil))
print(SampleReport([]).range == nil)
