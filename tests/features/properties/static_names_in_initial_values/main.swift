var plain = Plain()
print(plain.name, plain.half, plain.made, plain.later(), plain.list, plain.hidden, plain.both)
plain.watched = 8
print(Plain(name: "given", list: []).half, Plain(watched: 1).watched)
print(Of(value: 1).kind, Of(value: "x").kinds)
print(Middle().sum, Last().sum, Last().part, Last().other)
print(Screen(title: "t").show())
