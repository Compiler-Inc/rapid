let bolts = Crate(label: Label(row: 2, shelf: 7), pieces: 40)
let brushes = Crate(label: Label(row: 2, shelf: 8), pieces: 12)
print(sameShelf(bolts, brushes), sameShelf(bolts, bolts))
print(total([bolts, brushes], in: .paint), total([bolts, brushes], in: .tools))
