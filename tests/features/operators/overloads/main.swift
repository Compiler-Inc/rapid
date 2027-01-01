let a = Vector(x: 1.5, y: -2)
let b = Vector(x: 10, y: 0.25)
let sum = a + b
let difference = a - b
print(sum.x, sum.y, difference.x, difference.y)
let right = a * 3
let left = 3 * a
print(right.x, right.y, left.x, left.y)
print(a == b, a == Vector(x: 1.5, y: -2), a < b, b < a)
let end = position(from: a, speed: b, after: 4)
print(end.x, end.y)
let total = path([a, b, b])
print(total.x, total.y)
