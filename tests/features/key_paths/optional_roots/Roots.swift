struct Box { var size: Int? = 1; var inner: Inner? = Inner(); struct Inner { var depth = 2 } }
final class Link { var next: Link?; var value = 3; init(next: Link? = nil) { self.next = next } }
extension Optional { var isThere: Bool { self != nil } }

func show(_ path: AnyKeyPath) { print(type(of: path), type(of: path).rootType, type(of: path).valueType) }

func roots() {
    show(\Int?.self)
    show(\Int?.!)
    show(\Link?.?.next)
    show(\Int?.isThere)
    show(\Box?.?.size)
    show(\Box?.?.inner?.depth)
    show(\Box?.!.size)
    show(\Box.Inner?.?.depth)
    show(\[Box]?.?.count)
    show(\[Int?].first)
    show(\Box.size?.self)
    show(\Box.size!)
}
