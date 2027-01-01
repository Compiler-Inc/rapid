func show(_ spot: Spot) -> String { return "spot \(spot.x) \(spot.y)" }
func useSpot() { print(show(Spot(x: 1, y: 2))) }
