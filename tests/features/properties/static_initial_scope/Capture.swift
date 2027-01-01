struct MissingCapture {
    static let value: Int = { [self] in 1 }()
}
