@testable import Lib

class Square: Shape {
    override func area() -> Int { super.area() + 1 }
    override class func kind() -> String { "square" }
    override var half: Int { 100 }
}
class Mine: Base { override func name() -> String { "mine" } }

func describe(_ s: Shape) { print(s.area(), type(of: s).kind(), s.half) }

func subclasses() {
    describe(Square(side: 3))
    describe(Shape(side: 3))
    print(Mine().greet())
}
