import Marks

final class Mutable { var number = 1 }
typealias Shared<T: Sendable> = Wide<Int, T>
final class WrongShared: Shared<Mutable> {}
