struct Shape {
    var width: Double
    var sides: Int8
    var title: String
}

@dynamicMemberLookup
final class Proxy {
    private var shape: Shape
    private(set) var writes = 0

    init(_ shape: Shape) {
        self.shape = shape
    }

    subscript<Value>(dynamicMember path: WritableKeyPath<Shape, Value>) -> Value {
        get { shape[keyPath: path] }
        set {
            writes += 1
            shape[keyPath: path] = newValue
        }
    }
}
