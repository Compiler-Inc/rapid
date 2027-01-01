class Courier {
    let name: String
    var trips = 0

    init(name: String) {
        self.name = name
    }

    func carry(_ basket: Basket) async -> String {
        trips += 1
        let load = await basket.total
        return "\(name) carries \(load)"
    }
}

final class CarefulCourier: Courier {
    override func carry(_ basket: Basket) async -> String {
        let text = await super.carry(basket)
        let top = (try? await basket.heaviest) ?? -1
        return "\(text) top \(top)"
    }
}

func deliver() async -> [String] {
    var basket = await Basket.filled(tag: 9, with: [1.5, 20.25])
    let count = await basket.add(3)
    let couriers: [Courier] = [Courier(name: "ida"), CarefulCourier(name: "olaf")]
    var lines = ["count \(count)"]
    for courier in couriers {
        lines.append(await courier.carry(basket))
        lines.append(await courier.carry(Basket(tag: -1)))
        lines.append("trips \(courier.trips)")
    }
    return lines
}
