struct Shared<Value> {
    let memory: UnsafeMutablePointer<Value>
    var own: Value

    func push<T>(_ element: T) where Value == [T] {
        memory[0].append(element)
        memory.pointee.append(element)
    }

    mutating func keep<T>(_ element: T) where Value == [T] {
        own.append(element)
        own += [element]
        own[0] = element
    }

    func total<T>(with _: T) -> Int where Value == [T] { memory[0].count + own.count }
}

extension Shared where Value == [String] {
    mutating func close() {
        own.append("end")
        memory[1].append("last")
    }
}
