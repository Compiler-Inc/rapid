var p = Point(x: 1, y: 2)
print(p.dot(Point(x: 3, y: 4)))
p.move(by: 10)
print(p.x, p.y, diagonal(4).x, diagonal(4).dot(p))
