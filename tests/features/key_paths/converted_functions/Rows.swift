struct Row {
    var count = 1
    var note: String?
}

class Shape {
    var sides = 3
    var inner: Shape?
}

final class Square: Shape {
    let name = "square"
}
