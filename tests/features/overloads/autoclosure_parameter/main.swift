struct Level {
    func choose<T>(_ value: @escaping () -> T) -> T { value() }
    func choose<T>(_ value: @autoclosure @escaping () -> T) -> T { choose(value) }
}

print(Level().choose(5))
print(Level().choose({ 7 }))
