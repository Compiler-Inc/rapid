print(label(true)(), label(false)(), scaled(true, 5), scaled(false, 5), both())
let c = counter()
print(c.up(), c.up(), c.down(5))
print(maybe(true)?() ?? 0, maybe(false) == nil)
