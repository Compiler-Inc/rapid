func position(of folder: Folder, in list: [Folder]) -> Int {
    var index = 0
    for candidate in list {
        if candidate === folder {
            return index
        }
        index += 1
    }
    return -1
}

func compare(_ left: Folder?, _ right: Folder?) -> String {
    if left === right {
        return "same"
    }
    if left !== nil && right !== nil {
        return "different"
    }
    return "one missing"
}

func rename(_ folder: Folder, to title: String) -> Folder {
    folder.title = title
    folder.size += 5
    return folder
}
