protocol Shape {}
struct Square: Shape {}
class Animal {}
final class Cat: Animal {}
struct Box<Content> {
    func ofContent() -> Any.Type {
        let content = Content.self
        return type(of: content)
    }
    func ofSelf() -> Any.Type {
        let mine = Self.self
        return type(of: mine)
    }
}
enum Side { case left, right }
extension Tree {
    func d() -> Any.Type { let mine = Self.self; return type(of: mine) }
    func a() -> Any.Type { type(of: type(of: self)) }
}
func ofObject(_ kind: AnyObject.Type) -> Any.Type { type(of: kind) }
