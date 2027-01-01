protocol Format {}
struct Code: Format {}
extension Format where Self == Code {
    static var code: Self { .init() }
}
struct Factory<T: Format> {
    static var code: Factory<Code> { .init() }
}
struct Box<T: Format> {
    let n: Int
    init(format: T) { n = 1 }
    init(format: Factory<T>) { n = 2 }
}
print(Box(format: .code).n)
print(Box(format: Code()).n)
