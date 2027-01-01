class Part {
    var size = 2
}

protocol Sized: Part {}
protocol Named {
    var name: String { get }
}
protocol Kept: AnyObject, Named {}
protocol Deep: Kept {}

final class Wheel: Part, Sized, Deep {
    var name: String { "wheel \(size)" }
}

final class Owner {
    var wheel: Wheel? = Wheel()
}
