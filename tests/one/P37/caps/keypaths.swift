struct Point { var x: Int }
func path() -> KeyPath<Point, Int> { return \Point.x }
