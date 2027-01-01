let desk = Desk(["a", "bc"])
let point = Point(x: 4, y: 2)
print(sum(point), label(desk), point == Point(x: 4, y: 2), point == moved(point))
for line in await elsewhere(desk, point) { print(line) }
