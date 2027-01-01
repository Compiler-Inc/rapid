func defaultFlag() -> Bool { true }
func defaultTag() -> String { "base" }

class Box<T> {
    var value: T
    var flag: Bool
    var tag: String

    init(_ value: T, flag: Bool = defaultFlag(), tag: String = defaultTag()) {
        self.value = value
        self.flag = flag
        self.tag = tag
    }
}

class GenericSub<T>: Box<T> {}
class ConcreteSub: Box<Int> {}

class OptBase<T> {
    var item: T?
    var label: String

    init(_ item: T? = nil, label: String = defaultTag()) {
        self.item = item
        self.label = label
    }
}

class OptSub<T>: OptBase<T> {}
class OptConcreteSub: OptBase<String> {}

class SeedBase<T> {
    var seed: Int
    var marker: String

    init(seed: Int = 7) {
        self.seed = seed
        self.marker = "seeded"
    }
}

class SeedConcrete: SeedBase<Double> {}

class SeedGrandChild: SeedConcrete {
    var extra: Int

    init(extra: Int) {
        self.extra = extra
    }
}
