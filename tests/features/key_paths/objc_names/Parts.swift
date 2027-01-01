import Foundation

struct Paint {
    var coats = 2
}

final class Wheel: NSObject {
    @objc var radius = 30
    @objc(tyreLabel) var label = "winter"
    @objc var spare: Wheel?
    var worn = false
}

@objcMembers
class Vehicle: NSObject {
    var wheel = Wheel()
    var towed: Vehicle?
    var paint = Paint()
    var size = (long: 4, wide: 2)
    @objc(isMoving) var moving = false
    @nonobjc var notes = 0
    @objc private var hidden = 1

    var speed: Int { 80 }

    @nonobjc static func inner() -> [AnyKeyPath] {
        return [\Vehicle.towed?.hidden]
    }
}

final class Van: Vehicle {
    @objc weak var owner: Van?
    var seats = 5
    override var speed: Int { 60 }
}

extension Vehicle {
    @objc(twiceAsFast) var fast: Int { speed * 2 }
    @nonobjc var slow: Int { speed / 2 }
}
