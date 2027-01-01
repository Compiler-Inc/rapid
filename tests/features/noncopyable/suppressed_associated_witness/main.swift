#if !hasFeature(SuppressedAssociatedTypes)
#error("Missing associated type suppression")
#endif

protocol Factory {
    associatedtype Product: ~Copyable
    func make() -> Product
}

struct Token: ~Copyable {
    let value: Int
}

struct Maker: Factory {
    func make() -> Token { Token(value: 17) }
}

func use<F: Factory>(_ factory: F, _ inspect: (borrowing F.Product) -> Int) -> Int {
    let product = factory.make()
    return inspect(product)
}

print(use(Maker()) { $0.value })
