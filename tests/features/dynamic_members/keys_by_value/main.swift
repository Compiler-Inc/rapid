var box = Box()
box.font = Face(n: 1)
print(box.held.keys.sorted())
box.font = Tint(n: 2)
box.mark = 3
print(box.held.keys.sorted())
let face: Face? = box.font
let tint: Tint? = box.font
print(face?.n ?? 0, tint?.n ?? 0, box.mark ?? 0)
