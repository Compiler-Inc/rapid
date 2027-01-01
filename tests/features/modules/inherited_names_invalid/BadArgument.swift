import Marks

struct Unconstrained {}
typealias FixedRight<T: Equatable> = Pair<T, Int>
final class WrongParent: FixedRight<Unconstrained> {}
