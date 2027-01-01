let slots: [Slot] = [.taken(0), .taken(1), .free]
for a in slots { print(slots.map { same(a, $0) }) }
let words: [Word] = [.text("a"), .text("b"), .text(""), .missing]
for a in words { print(words.map { same(a, $0) }) }
print(Set(slots + slots).count, Set(words + words).count)
