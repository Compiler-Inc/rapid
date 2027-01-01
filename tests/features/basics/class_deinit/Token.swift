final class Token {
    let id: Int

    init(id: Int) {
        self.id = id
    }

    deinit {
        print("gone", id)
    }
}
