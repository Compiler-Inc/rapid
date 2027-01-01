open class BasePresenter<S, A, E> {
    public var state: S
    public var count: Int = 10
    public final var finalCount: Int = 20
    private var secret: Int = 99
    public init(state: S) {
        self.state = state
    }
}

open class PlainBase {
    public var a: Int = 1
    private var hidden: Int = 2
    public init() {}
}
