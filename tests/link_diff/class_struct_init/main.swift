// A class whose initializer stores struct arguments, the first of them from the first slot of its frame.
@inline(never) func text(_ n: Int) -> String { "a text that needs a heap buffer, number \(n)" }
var all: [Holder] = []
for i in 0..<20 { all.append(Holder(name: Name(text: text(i), n: i), outer: Outer(name: Name(text: text(-i), n: 2 * i)))) }
let copies = all.map { $0.outer }
for h in all {
    h.name.n += 1
    h.name.text += "!"
    h.outer = Outer(name: h.name)
}
all.removeFirst(15)
print(all.map { "\($0.name.text) \($0.name.n) \($0.outer.name.text)" })
print(copies.map { $0.name.n }.reduce(0, +), copies[3].name.text)
let card = Card(tag: Tag(text: text(1), n: 1))
let tag = card.tag
card.tag.n = 2
card.tag.text += "?"
print(card.tag.text, card.tag.n, tag.text, tag.n)
