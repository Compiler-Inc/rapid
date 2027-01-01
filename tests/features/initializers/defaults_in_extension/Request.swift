struct Request {
    var path: String
    var size: Int
}

extension Request {
    var address: String {
        get { "/" + path }
        set { path = newValue }
    }

    init(address: String, size: Int = 3, scale: Int = 2) {
        self.init(path: address, size: size * scale)
    }
}
