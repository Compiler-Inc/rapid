let xs = dec([Item].self, "[{\"id\":\"7\",\"name\":\"t\",\"kind\":\"zz\"},{\"id\":8,\"tags\":[\"q\"]},{\"id\":9,\"name\":3,\"kind\":\"b\"}]") ?? []
for x in xs { print(x.id, x.title, x.tags, x.kind) }
_ = dec(Item.self, "{\"id\":\"x\"}")
