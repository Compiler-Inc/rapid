/* Only the clause that the conformance to Holder belongs to says what Item is. */
struct Stated: Holder {}
extension Stated: First<Int> {}

struct Follows: First<Int> {}

struct FollowsEarlier: Second {}
extension FollowsEarlier: First<Int> {}

struct StatedLater: First<Int> {}
extension StatedLater: Holder {}

struct Beside: Holder, First<Int> {}

struct TwoExtensions {}
extension TwoExtensions: First<Int> {}
extension TwoExtensions: Second<Bool> {}

/* An associated type of the same name in the same clause is that type too. */
struct SameName: Other, Holder<Int> {}

func places() -> [String] {
    [item(Stated()) + first(Stated()), item(Follows()) + first(Follows()),
     item(FollowsEarlier()) + first(FollowsEarlier()), item(StatedLater()) + first(StatedLater()),
     item(Beside()) + first(Beside()), item(TwoExtensions()) + first(TwoExtensions()),
     item(SameName()) + other(SameName())]
}
