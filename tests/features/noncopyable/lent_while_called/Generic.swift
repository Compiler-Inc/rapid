func overwrite<Item: ~Copyable>(_ old: consuming Item, with new: consuming Item, _ look: (borrowing Item) -> Void) {
    look(old)
    old = new
    look(old)
    print("end of overwrite")
}

func overwriteCallers<Item: ~Copyable>(_ place: inout Item, with new: consuming Item) {
    place = new
    print("end of callers")
}

func overwriteHolder<Item: ~Copyable>(_ holder: inout Holder<Item>, with new: consuming Item) {
    holder = Holder(content: new)
    print("end of holder")
}

func replace<Item: ~Copyable>(on shelf: Shelf<Item>, with item: consuming Item) {
    shelf.item = item
    print("end of replace")
}
