let m = stepped(Mixed(small: -7, wide: -3000, word: 4_000_000_000, byte: 250, total: 12), by: 30)
print(m.small, m.wide, m.word, m.byte, m.total, smallest(m), widest(m))
