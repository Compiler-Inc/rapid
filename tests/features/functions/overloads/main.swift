for line in describeAll() { print(line) }
print(describe(5))
print(describe(5.0))
print(describe(value: 5))
let end = travel(Marker(x: 1, y: 2))
print(end.x, end.y)
var marker = Marker(x: -3, y: 7)
marker.move(by: -2)
print(marker.x, marker.y)
