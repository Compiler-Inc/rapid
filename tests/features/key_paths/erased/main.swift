var crate = Crate()
print(describe(crate))
crate.note = "light"
crate.size.height = 9
print(describe(crate).dropFirst().prefix(2))
print(sum(crate, [\.size.height, \.count, \.label]))

let mixed: [AnyKeyPath] = [\Crate.label, \Size.width, \Shelf.crates.count, \[Int].[1]]
print(find(crate, mixed), find(Shelf(), mixed), find([7, 8], mixed))
let wide: PartialKeyPath<Size> = \.width
print(crate[keyPath: \.size][keyPath: wide], Size()[keyPath: wide] as? Double == 2.5)
