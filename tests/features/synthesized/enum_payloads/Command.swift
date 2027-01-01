enum Direction: Hashable {
    case north, south, east, west
}

enum Command: Hashable {
    case stop
    case move(Direction, steps: Int)
    case say(String)
    case wait(seconds: Double)
    case repeated([Command])
    case resume
}
