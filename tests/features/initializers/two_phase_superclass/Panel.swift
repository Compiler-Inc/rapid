func trace(_ text: String, _ value: Int) -> Int {
    print("eval \(text)")
    return value
}

class Panel {
    var width = trace("width", 320)
    let height: Int
    var children: [String] = []

    init(height: Int) {
        print("panel begins")
        self.height = height
        configure()
        print("panel ends")
    }

    func configure() {
        children.append("base \(width)x\(height)")
    }
}
