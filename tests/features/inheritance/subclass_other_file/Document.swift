class Document {
    let id: Int
    var title: String
    var draft: Bool = true
    var rating: Double?
    private var revision: Int16 = 400

    init(id: Int, title: String) {
        self.id = id
        self.title = title
    }

    func save() -> Int16 {
        revision += 1
        draft = false
        return revision
    }

    func header() -> String {
        return "#\(id) \(title) \(draft) \(rating ?? -1)"
    }
}
