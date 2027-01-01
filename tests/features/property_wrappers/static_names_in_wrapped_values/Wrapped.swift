/* Also where the initial value of a wrapped property or an argument of its wrapper moves into an initializer. */

@propertyWrapper struct Times {
    var wrappedValue: Int
    init(wrappedValue: Int, by factor: Int = 1) { self.wrappedValue = wrappedValue * factor }
}

@propertyWrapper struct Late<T> {
    var wrappedValue: T
    init(wrappedValue: @autoclosure () -> T) { self.wrappedValue = wrappedValue() }
}

struct Implicit {
    static let three = 3
    static func seven() -> Int { 7 }
    @Times var plain = three
    @Times(by: three) var scaled = seven()
    @Times(by: three) private var own = 2
    @Late var late = [three]
    var sum: Int { plain + scaled + own + late[0] }
}

struct Written {
    static let three = 3
    let id: Int
    @Times(by: three) var scaled = three
    @Late private var late = three
    init(id: Int) { self.id = id }
    init(scaled: Int) { id = 0; self.scaled = scaled }
    var sum: Int { id + scaled + late }
}

final class Shared {
    static let three = 3
    @Times(by: three) var scaled = three
    @Late var late = { three }()
}
