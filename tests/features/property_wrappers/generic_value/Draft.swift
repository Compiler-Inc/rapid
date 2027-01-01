struct Draft {
    @Tracked var flag: Bool = false
    @Tracked var title: String = "none"
    @Tracked var score = 1.5
    @Tracked var parent: Int? = nil

    mutating func undoTitle() {
        _title.undo()
    }
}

func edit(_ draft: Draft) -> Draft {
    var result = draft
    result.flag.toggle()
    result.title += "!"
    result.title = "[" + result.title + "]"
    result.score *= 3
    result.parent = 44
    return result
}

func depth(_ draft: Draft) -> Int {
    return draft.$flag.count + draft.$title.count * 10 + draft.$score.count * 100 + draft.$parent.count * 1000
}
