let loads: [Load] = [
    .idle,
    .done(.value(42)),
    .done(.value(nil)),
    .done(.list([])),
    .done(.list(["one", "two"])),
    .failed(code: 404, retry: true),
    .failed(code: 500, retry: false),
    .failed(code: 7, retry: nil),
]
print(describe(nil))
for load in loads {
    print(describe(load))
}
for (i, a) in loads.enumerated() {
    print(i, describe(merged(a, loads[1])), describe(merged(loads[4], a)), describe(merged(loads[5], a)), separator: " | ")
}
print(depth(nil), depth(.some(nil)), depth(-8), separator: ", ")
