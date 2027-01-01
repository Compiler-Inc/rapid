struct Title { var raw: String; var folded: String }

// Accessors that lend something: a value made for the change, and a stored one.
struct Entry {
    var title: Title
    var count = 0
    var text: String {
        get { "\(count)" }
        _modify {
            var lent = "\(count)"
            defer { count = Int(lent) ?? -1 }
            yield &lent
        }
    }
    var direct: Title {
        _read { yield title }
        _modify { yield &title }
    }
}
