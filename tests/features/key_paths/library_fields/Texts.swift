import Foundation

func texts() {
    var text = AttributedString("over here")
    text.link = URL(string: "a:b")
    print(text.link as Any)
    if let here = text.range(of: "here") {
        text[here].link = URL(string: "c:d")
        text[here].languageIdentifier = "nl"
        print(text[here].link as Any)
    }
    for run in text.runs { print(run.link as Any, run.languageIdentifier as Any) }
    var words = AttributeContainer()
    words.link = URL(string: "x:y")
    print(words.link as Any, words.languageIdentifier as Any)
}
