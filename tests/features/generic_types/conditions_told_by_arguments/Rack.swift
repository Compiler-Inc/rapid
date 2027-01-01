protocol Listed {
    func line(_ extra: Int) -> String
    func lines() -> String
}

extension Listed {
    func lines() -> String {
        return line(1) + ", " + line(2)
    }
}

class Holder<Item: Named> {}

class Rack<Content, Tag, Score> {
    let number: Int

    init(number: Int) {
        self.number = number
    }
}

extension Rack: Listed where Content: Holder<Tag>, Tag: Named, Score: Rated {
    func line(_ extra: Int) -> String {
        return "\(Tag.name) \(Score.rate) \(number + extra)"
    }
}
