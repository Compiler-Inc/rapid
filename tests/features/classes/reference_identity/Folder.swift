final class Folder {
    var title: String
    var size: Int

    init(title: String, size: Int) {
        self.title = title
        self.size = size
    }

    func isSame(as other: Folder) -> Bool {
        return self === other
    }
}

func duplicate(_ folder: Folder) -> Folder {
    return Folder(title: folder.title, size: folder.size)
}
