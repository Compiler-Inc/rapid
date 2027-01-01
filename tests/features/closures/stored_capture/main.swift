var first: Marker? = Marker(11)
let second = Marker(22)
let outer = first!.nested()
let inner = outer()
let earlier = snapshot(first!, second)
let holder = Holder()
holder.current = first
let field = holder.reader()
holder.current = second
var pinned: (() -> Int)? = pin(first!)

first = nil
print("pinned", inner(), earlier(), field(), pinned!())
pinned = nil
print("released", inner(), earlier(), field(), outer()())
print("borrowed", borrowed(second)(), unchecked(second)(), second.value)
