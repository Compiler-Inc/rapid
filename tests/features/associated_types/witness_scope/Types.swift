protocol Source { associatedtype Part }
protocol Whole { associatedtype Part where Self == Part }

struct Piece<Part>: Whole { var value: Part }

struct Shelf<T> {}
extension Shelf: Source where T == Int { typealias Part = Int }
extension Shelf: Whole where T == String {}

struct Split<T, U> { typealias Part = U }
extension Split: Source where T == Int {}

func specialized() { print(Shelf<String>.Part.self) }

#if swift(<6)
class Base<T>: Whole {}
final class Child: Base<Int> {}
#endif
