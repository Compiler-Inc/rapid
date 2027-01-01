// Shelves.swift has the classes.
func show<T>(_ shelf: Shelf<T>) { print(type(of: shelf), shelf.text()) }
show(Shelf([1, 2]))
show(NamedShelf([Cat(), Cat()]))
let long = LongShelf<[Cat]>([Cat()])
show(long)
print(long.first(), Inner(Cat()).value.name)
