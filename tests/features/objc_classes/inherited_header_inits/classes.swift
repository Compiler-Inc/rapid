import Foundation

/// Takes over init() of a class of a header, where it is a convenience init for some of them.
final class Job: Operation, @unchecked Sendable {
    let steps = Counter()
    override func main() { steps.count += 2 }
}

final class Counter: NSObject {
    var count = 1
}

class Rules: NumberFormatter, @unchecked Sendable {
    var name = "rules"
}

final class Lines: NSMutableString, @unchecked Sendable {
    private var text = ""
    override var length: Int { text.utf16.count }
    override func character(at index: Int) -> unichar { Array(text.utf16)[index] }
    override func replaceCharacters(in range: NSRange, with new: String) {
        text = (text as NSString).replacingCharacters(in: range, with: new)
    }
}
