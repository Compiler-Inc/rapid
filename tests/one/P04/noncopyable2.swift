public protocol NCp: ~Copyable { associatedtype E: ~Copyable; var x: E { get }; func q(); var y: Int { get set } }
public protocol NR: ~Copyable { var x: Self { get }; subscript(i: Int) -> Self { get set } }
