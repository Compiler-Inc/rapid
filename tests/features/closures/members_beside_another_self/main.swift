let one = Point(x: 1), two = Point(x: 2)
print(one.plain(two), one.unwrapped(two), one.unwrapped(nil), one.each([two, Point(x: 3)]))
print(one.chosen(two), one.chosen(nil), one.mapped(two), one.parameters([two, one]), one.later(two)())
var moving = one
print(moving.moved(two), moving)
moving.doubled = 60
print(moving.doubled, moving)
print(Pair(a: 1, b: "b").with(Pair(a: 2, b: 2.5)), Name(letters: "n").beside(4))

let box = Box(3), other = Box(4)
print(box.both(other), Box.limits(Other.self), box.inner(other), box.value(other))
print(box.weakly()(), box.strongly()(), box.named(other)(), box.quickly(other), box.quickly(nil))
