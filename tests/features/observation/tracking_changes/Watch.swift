import Observation

func watchCount(_ basket: Basket, name: String) -> Int {
    return withObservationTracking {
        basket.count * 10
    } onChange: {
        print("\(name): count will change")
    }
}

func watchText(_ basket: Basket) -> String {
    return withObservationTracking {
        "\(basket.owner) \(basket.weight)"
    } onChange: {
        print("text will change")
    }
}
