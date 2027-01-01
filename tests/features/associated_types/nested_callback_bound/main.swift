let entries = [Entry(payload: 3), Entry(payload: 5)]
print(entries.fold(0, +))
print(entries.choose { $0 > 4 ? $0 * 2 : nil })
