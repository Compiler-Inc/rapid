// Shelves.swift has the classes, Calls.swift the calls.
func any<S: Source>(_ shelf: Shelf<S>, _ item: S.Item) {
    print(put(shelf, item), last(shelf, [item, shelf.source.make()]) as Any, top(shelf), at(shelf, 3))
}
func words<S: Source>(_ shelf: WordShelf<S>) where S.Item == String {
    print(putWord(shelf, "a"), lastWord(shelf, ["b", "c"]) ?? "none", topWord(shelf), wordAt(shelf, 2))
}

let word = WordShelf(Words()), loud = LoudShelf(Words())
any(Shelf(Pairs()), (1, "one"))
any(Shelf(Words()), "plain")
any(word, "f")
any(loud, "g")
words(word)
words(loud)
print(written(Fixed<Words>(), "d"), plain(Fixed<Words>(), "e"))
print(written(Below<Words>(), "d"), plain(Below<Words>(), "e"))
print(Below<Words>().written("h"), (word as Shelf<Words>).put("i"))
