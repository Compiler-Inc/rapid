import Foundation

func orderText(_ order: Order) throws -> String {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    return String(decoding: try encoder.encode(order), as: UTF8.self)
}

func order(from text: String) throws -> Order {
    try JSONDecoder().decode(Order.self, from: Data(text.utf8))
}

func moved(_ order: Order, dx: Double) -> Order {
    var copy = order
    copy.ship.geo.x += dx
    copy.bill?.number *= 2
    return copy
}
