var box = Box(tag: 9, width: 3, label: "crate", counts: [70, 80, 90])
let before = box
reshape(&box)
print(box.tag, box.width, box.label, box.counts)
box.grow()
print(box.width, box.counts)
shrinkArea(of: &box)
print(box.width, box.area)
print(before.tag, before.width, before.label, before.counts)
var numbers = [6, 7, 8]
bumpEvery(&numbers)
bump(&numbers[2], by: 1)
print(numbers)
var left = "left"
exchange(&left, &box.label)
print(left, box.label)
var text: String? = "note"
print(clear(&text), text ?? "nil", clear(&text), text ?? "nil")
