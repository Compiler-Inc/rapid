class Widget {
    let id: Int
    var caption: String

    required init(id: Int) {
        self.id = id
        self.caption = "widget"
    }

    func clone() -> Self {
        return type(of: self).init(id: id + 1)
    }

    func describe() -> String { "\(caption) \(id)" }
}
