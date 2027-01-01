open class Base {
    public let mode: Int

    public init(mode: Int = 5) {
        self.mode = mode
    }

    @_spi(Internal)
    public init(mode: Int = 5, extra: Int? = nil) {
        self.mode = extra ?? mode
    }
}
