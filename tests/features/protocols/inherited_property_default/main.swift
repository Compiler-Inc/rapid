func inspect<T: Wrapped>(_ value: T) {
    var value = value
    print(value.current)
    print(T.container, type(of: value.instance))
    T.container = T.container
    value.instance = value.instance
}
inspect(Base())
inspect(Derived())
