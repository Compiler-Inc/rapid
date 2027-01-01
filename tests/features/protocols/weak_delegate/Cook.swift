final class Cook: OvenDelegate {
    let name: String
    private(set) var readings: [Int] = []

    init(name: String) {
        self.name = name
    }

    deinit {
        print("cook \(name) left after \(readings.count) readings")
    }

    func oven(_ oven: Oven, reached degrees: Int) {
        readings.append(degrees)
    }

    func ovenDidFinish(_ oven: Oven) {
        print("\(name) sees \(oven.model) done at \(oven.degrees)")
    }
}

func shift(_ name: String, at oven: Oven, steps: Int) {
    let cook = Cook(name: name)
    withExtendedLifetime(cook) {
        oven.delegate = cook
        print("on duty: \(oven.delegateName)")
        oven.heat(steps: steps)
        print(cook.readings)
    }
}
