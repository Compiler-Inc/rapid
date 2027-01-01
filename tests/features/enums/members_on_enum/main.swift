print(Direction.start.rawValue, Direction.start.opposite.rawValue, Direction.start.isVertical)
print(Direction.east.turned(right: 6).rawValue, Direction.west.opposite.isVertical)
for direction in walk([0, 90, 180, 270, 359]) {
    print(direction.rawValue, direction.isVertical)
}
var lamp = Lamp.off
lamp.dim(by: 5)
print(lamp.level)
lamp.toggle()
print(lamp.level)
lamp.dim(by: 25)
print(lamp.level)
lamp.dim(by: 45)
print(lamp.level)
lamp.toggle()
lamp.toggle()
print(lamp.level)
