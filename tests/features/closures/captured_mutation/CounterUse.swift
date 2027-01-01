func drain(_ next: () -> Int, count: Int) -> [Int] {
    var values: [Int] = []
    for _ in 0..<count {
        values.append(next())
    }
    return values
}

func localMutation(_ words: [String]) -> String {
    var longest = ""
    var length = 0
    let visit = { (word: String) in
        length += word.count
        if word.count > longest.count {
            longest = word
        }
    }
    for word in words {
        visit(word)
    }
    longest += "!"
    visit("ox")
    return "\(longest) \(length)"
}
