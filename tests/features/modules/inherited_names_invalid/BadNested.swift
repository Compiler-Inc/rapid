import Marks

struct Holder<U> {
    typealias Right<T: Equatable> = Wide<U, T>
}
struct NotEqual {}
final class WrongMember: Holder<Int>.Right<NotEqual> {}
