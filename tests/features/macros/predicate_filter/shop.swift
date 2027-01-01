import Foundation

struct Item: Sendable {
    var name: String
    var price: Double
    var stock: Int
    var tags: [String]
    var note: String?
}

let shelf = [
    Item(name: "Lamp", price: 20, stock: 3, tags: ["light", "home"], note: nil),
    Item(name: "Chair", price: 45.5, stock: 0, tags: ["home"], note: "oak"),
    Item(name: "Rope", price: 7.25, stock: 12, tags: [], note: "10 m"),
]
