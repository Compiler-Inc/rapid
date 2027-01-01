struct Engine {
    var power: Int
    var fuel: String
}

struct Car {
    var doors: Int8
    var engine: Engine
    var trips: [Double]
}

final class Garage {
    let name: String
    var car: Car
    var visits: Int = 3

    init(name: String, car: Car) {
        self.name = name
        self.car = car
    }

    var power: Int {
        get { car.engine.power }
        set {
            visits += 100
            car.engine.power = newValue
        }
    }
}
