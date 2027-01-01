print(await meters(), Meter(positive: -1) == nil)
print(await Meter(slow: 3).text(), await Meter(slow: 9).text())
print(try await Meter(checked: 4).text())
do { _ = try await Meter(checked: -4) } catch { print("threw", error) }
print(await Meter(maybe: 0) == nil, await Meter(maybe: 8)?.text() ?? "nil", await Meter(maybe: -8)?.text() ?? "nil")
