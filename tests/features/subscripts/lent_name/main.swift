var entry = Entry(title: Title(raw: "a", folded: "b"), count: 7)
entry.text += "3"
print(entry.count, entry.text)
entry.direct.raw += "zz"
print(entry.direct.raw, entry.title.raw)
entry.text.append("x")
print(entry.count)
