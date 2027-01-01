class Tree {
    required init() {}
    class func b() -> Any.Type { type(of: self) }
    class func c() -> Any.Type { let mine = self; return type(of: mine) }
}
final class Oak: Tree {}
struct Garden { var kind: Tree.Type }
