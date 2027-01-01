print(before(Tag(text: "tag")), before(Plain()))
print(after(Tag(text: "tag")), after(Plain()))
print(direct(Tag(text: "tag")), Plain()+++)
print(both(Label(text: "label")))
print(both(Loose(number: 4)))
for frame in frames([Label(text: "a"), Counter(), Loose()]) { print(frame) }
print(repeated(Twice()), Twice()+++)
