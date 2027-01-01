class Truck: Vehicle {
    override var wheels: Int { 18 }
    override var title: String { "truck" }
    override var load: Double {
        get { super.load + 100 }
        set { super.load = newValue / 2 }
    }
}

final class Scooter: Vehicle {
    var limit = 45

    override var wheels: Int { 2 }
    override var speed: Int {
        get { super.speed }
        set { super.speed = newValue > limit ? limit : newValue }
    }
}

func drive(_ vehicle: Vehicle, faster: Int, cargo: Double) -> String {
    vehicle.speed += faster
    vehicle.load = cargo
    return vehicle.summary
}
