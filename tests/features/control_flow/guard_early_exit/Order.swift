struct Order {
    var code: Int8
    var customer: String?
    var quantity: Int
    var price: Double?
}

func validate(_ order: Order) -> String {
    guard order.code > 0 else {
        return "bad code \(order.code)"
    }
    guard let customer = order.customer, !customer.isEmpty else {
        return "no customer"
    }
    guard order.quantity > 0, let price = order.price else {
        return "nothing to bill \(customer)"
    }
    let amount = Double(order.quantity) * price
    return "\(customer) pays \(amount)"
}
