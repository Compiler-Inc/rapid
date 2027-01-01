import Marks

struct NoMatch {}
typealias Narrow<T: Equatable> = Wide<Int, T>
final class WrongAlias: Narrow<NoMatch> {}
