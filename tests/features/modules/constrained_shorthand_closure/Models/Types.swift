public protocol Source {}
public protocol Destination {}
public struct Start: Source {}
public struct End: Destination {}
extension Source where Self == Start {
    public static var begin: Self { .init() }
}
extension Destination where Self == End {
    public static var finish: Self { .init() }
}
public struct Route<A: Source, B: Destination> {}
extension Route where B == End {
    public var count: Int { 41 }
}
extension Route {
    @available(*, unavailable)
    public var count: Int { 0 }
}
public func visit<A: Source, B: Destination, R>(_ left: A, _ right: B, _ use: (Route<A, B>) -> R) -> R {
    use(Route())
}
