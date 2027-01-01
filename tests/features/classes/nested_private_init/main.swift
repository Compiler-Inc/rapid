class Base {
    private init() {}
    final class First: Base { override init() { super.init() } }
    final class Second: Base {
        var number: Int
        init(number: Int = 8) {
            self.number = number
            super.init()
        }
    }
}
print(Base.Second().number)
