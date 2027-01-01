let docs = Folder(title: "docs", size: 12)
let alias = docs
let twin = duplicate(docs)
print(docs === alias, docs === twin, docs !== twin)
let renamed = rename(alias, to: "papers")
print(docs.title, docs.size, twin.title, twin.size, renamed === docs)
let shelf = [twin, Folder(title: "misc", size: 4), docs]
print(position(of: alias, in: shelf), position(of: twin, in: shelf))
print(position(of: duplicate(docs), in: shelf))
print(compare(docs, alias), compare(docs, twin), compare(nil, twin), compare(nil, nil))
print(docs.isSame(as: alias), twin.isSame(as: docs))
