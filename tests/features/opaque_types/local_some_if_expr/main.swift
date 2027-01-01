protocol Token {
    var text: String { get }
}

struct Word: Token {
    let text: String
}

func choose(_ maybe: String?) -> String {
    let item: some Token = if let maybe {
        Word(text: maybe)
    } else {
        Word(text: "none")
    }
    return item.text
}

print(choose("hi"), choose(nil))
