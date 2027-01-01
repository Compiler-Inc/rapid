func bump(_ car: inout Car, _ path: WritableKeyPath<Car, Int>, by n: Int) {
    car[keyPath: path] += n
}

func tuned(_ car: Car) -> Car {
    var copy = car
    bump(&copy, \.engine.power, by: 45)
    copy[keyPath: \.engine.fuel] = "diesel"
    copy[keyPath: \.trips[1]] *= -2
    let whole: WritableKeyPath<Car, Engine> = \.engine
    let fuel: WritableKeyPath<Engine, String> = \.fuel
    copy[keyPath: whole.appending(path: fuel)] += "+"
    return copy
}

func raise(_ garage: Garage, _ paths: [ReferenceWritableKeyPath<Garage, Int>]) {
    for path in paths {
        garage[keyPath: path] += 7
    }
}
