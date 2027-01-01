protocol Blank {
    static var blank: Self { get }
}

extension Optional: Blank {
    static var blank: Self { nil }
}

protocol Source {}
extension Source {
    func read<T: Blank>() -> T { T.blank }
    func read<T>() -> T { 17 as! T }
}

struct Reader: Source {}
func empty(_ value: @autoclosure () -> Any?) -> Bool {
    value() == nil
}

let reader = Reader()
let name: String? = reader.read()
let code: Int = reader.read()
print(name == nil, code, empty(reader.read()))
