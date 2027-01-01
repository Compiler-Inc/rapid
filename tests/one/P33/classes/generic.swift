// Generic types whose size does not depend on their arguments.
struct Fixed<T> { var p: [T]; var n: Int }
struct Hollow<T> { var n: Int32 }
enum Refs<T> { case a([T]), b }
enum Space<T> { struct In { var n: [T] = []; var u: UInt8 = 1 }; case never }
struct Around<T> { struct More<U: Hashable> { var u: Set<U>; var t: [T] } }
struct Many<A, B: Hashable, C, D> { var a: [A], b: [B: C], d: [D] }
final class Held { deinit { gone += 1 } }
struct Two<T, U> where T: Sequence, T.Element == U { var h: Held; var u: [U]; weak var w: Held? }
