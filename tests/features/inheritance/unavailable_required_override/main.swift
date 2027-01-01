class Root<T> {
    required init(tag: Int) {}
    init() {}
}
class Middle: Root<Int> {
    @available(*, unavailable)
    required init(tag: Int) { fatalError() }
    override init() { super.init() }
}
class Leaf: Middle {
    override init() { super.init() }
}
print(type(of: Leaf()))
