protocol Select {}
extension Select {
    static func pick<T>(_ flag: Box<Self, Bool>, _ first: Box<Self, T>, _ last: Box<Self, T>) -> Box<Self, T> {
        return flag.value ? first : last
    }
}

struct Box<F, T> { let value: T }
extension Box where F: Select, T == Bool {
    static func pick<T>(_ flag: Box<F, Bool>, _ first: Box<F, T>, _ last: Box<F, T>) -> Box<F, T> {
        return F.pick(flag, first, last)
    }
}

struct Choice: Select {}
print(Box<Choice, Bool>.pick(.init(value: true), Box<Choice, Int>(value: 8), .init(value: 6)).value)
