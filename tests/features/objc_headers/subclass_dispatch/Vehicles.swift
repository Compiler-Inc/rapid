import Foundation

class Car: Vehicle, Inspectable {
    var miles: Int = 100

    override init(name: String, wheels: Int) {
        super.init(name: name, wheels: wheels)
    }

    override func summary() -> String {
        "car:\(super.summary()):\(miles)"
    }

    override class func category() -> String {
        "\(super.category())>Car"
    }

    func inspectCode() -> Int {
        wheels * 10 + miles
    }

    func range() -> Int {
        miles
    }

    @objc func badge() -> String {
        "badge:\(name)"
    }

    @objc dynamic func horn() -> String {
        "beep"
    }

    class func fuel() -> String {
        "gas"
    }
}

class ElectricCar: Car {
    var bonus: Int = 50

    override func summary() -> String {
        "ev:\(super.summary())+\(bonus)"
    }

    override class func category() -> String {
        "\(super.category())>EV"
    }

    override func range() -> Int {
        super.range() + bonus
    }

    override func badge() -> String {
        "ev-\(super.badge())"
    }

    @objc dynamic override func horn() -> String {
        "quiet-\(super.horn())"
    }

    override class func fuel() -> String {
        "\(super.fuel())->electric"
    }
}
