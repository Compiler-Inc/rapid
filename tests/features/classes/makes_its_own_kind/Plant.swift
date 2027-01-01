class Plant {
    var height: Int
    required init(height: Int) { self.height = height }
    convenience init?(seed: Int) {
        if seed < 0 { return nil }
        self.init(height: seed)
    }

    func cutting() -> Self { .init(height: 1) }
    func grown() -> Self {
        let next = Self(height: height)
        next.height += 1
        return next
    }
    func asPlant() -> Plant { Self(height: 2) }
    func bed() -> [Plant] { [Self(height: 3), Self.init(height: 4)] }
    func sameKind() -> Self {
        let made = type(of: self).init(height: 9)
        return made
    }
}

final class Oak: Plant {
    static func planted() -> Oak? { Oak(seed: 5) }
    func acorn() -> Self { Self(height: 7) }
    func young() -> Oak { .init(height: 8) }
}

final class Moss {
    let shade: Int
    init(shade: Int) { self.shade = shade }
    func spread() -> Self { .init(shade: shade + 1) }
}
