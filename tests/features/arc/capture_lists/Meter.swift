final class Meter {
    var name: String
    var value: Int

    init(name: String, value: Int) {
        self.name = name
        self.value = value
    }

    func weakReader() -> () -> String {
        return { [weak self] in
            guard let self else { return "meter gone" }
            self.value += 1
            return "\(self.name) \(self.value)"
        }
    }

    func unownedAdder() -> (Int) -> Int {
        return { [unowned self] amount in
            self.value += amount
            return self.value
        }
    }

    func snapshot() -> () -> String {
        return { [name = self.name, old = value * 2] in "\(name) was \(old)" }
    }

    deinit {
        print("meter \(name) freed")
    }
}
