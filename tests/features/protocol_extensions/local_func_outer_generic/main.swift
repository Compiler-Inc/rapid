extension Collection {
    func pickUsingLocal<T>(_ value: T) -> (Element?, T) {
        func wrap<U>(_ x: U, _ fallback: T) -> (Element?, T) {
            return (self.first, fallback)
        }
        return wrap(0, value)
    }
}

print([4, 5].pickUsingLocal("ok").0!)
print([4, 5].pickUsingLocal("ok").1)
