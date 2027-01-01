struct Product {
    let name: String
    let cents: Int
    let stock: Int16
}

func names(_ products: [Product]) -> [String] {
    return products.map { $0.name }
}

func available(_ products: [Product], under limit: Int) -> [Product] {
    return products.filter { $0.stock > 0 && $0.cents < limit }
}

func worth(_ products: [Product]) -> Int {
    return products.reduce(0) { sum, product in
        sum + product.cents * Int(product.stock)
    }
}
