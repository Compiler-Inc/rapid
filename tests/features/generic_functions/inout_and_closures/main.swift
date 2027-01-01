var oak = Plank(length: 8.5, wood: "oak", knots: 2)
var pine = Plank(length: 3.25, wood: "pine from the northern slope", knots: -6)
exchange(&oak, &pine)
print(oak.wood, oak.length, oak.knots)
print(pine.wood, pine.length, pine.knots)
print(trim(&oak, by: 1.25), oak.knots)
do {
    print(try lengths(of: [oak, pine], minimum: 1))
    print(try lengths(of: [pine, oak], minimum: 5))
} catch PlankError.tooShort(let length) {
    print("too short", length)
}
let label = labelMaker(prefix: "no. ")
print(label(oak), label(pine))
print(converted([3, 5]) { "\($0 * $0)" })
var x = 5, y = -9
exchange(&x, &y)
print(x, y)
