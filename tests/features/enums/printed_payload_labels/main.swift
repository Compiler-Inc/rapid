print(Step.go(to: "a"), Step.stop)
print(Shape.circle(radius: 1.5), Shape.square(side: 2), Shape.point)
print(Failure.code(number: 3), Failure.lost)
print(Place.at(point: Point(x: 4)), Place.near(Point(x: 5)), Place.nowhere)
print(Choice.one(value: 6), Choice.other("b"), Choice<Int>.none)
print(Loose.item(7), Loose.empty)
for child in Mirror(reflecting: Step.go(to: "c")).children { print(child.label ?? "-", child.value) }
