var lamp = Box(code: -11, content: Lamp(watts: 4.5, room: "cellar", on: true))
let untouched = lamp
let old = relight(&lamp, room: "the upstairs reading corner")
print(text(lamp))
print(text(untouched))
print(old.watts, old.room, old.on)
var number = Box(code: 3, content: 1_000_000_007)
print(number.swap(for: -5), number.content, number.opened, number.code)
print(flippedCount(Pair(left: 9, right: "tail")))
let twice = Pair(left: true, right: 2.5).flipped.flipped
print(twice.left, twice.right)
