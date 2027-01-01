import Foundation

/// What a header calls with an error: the object that is asked must still be there when the error has been taken over.
@objc protocol Judge {
    func judge(_ text: String, failed error: any Error)
    @objc optional func settle(_ text: String, later error: (any Error)?)
}

class Lenient: NSObject, Judge {
    private(set) var seen: [String] = []
    class var name: String { "lenient" }
    class func isNoFailure(_ error: any Error) -> Bool { (error as NSError).code == 0 }

    func judge(_ text: String, failed error: any Error) {
        guard !Self.isNoFailure(error) else { seen.append("\(Self.name) \(text) fine"); return }
        seen.append("\(Self.name) \(text) \((error as NSError).domain) \((error as NSError).code)")
    }

    func settle(_ text: String, later error: (any Error)?) {
        seen.append("\(Self.name) \(text) later \(error.map { "\(($0 as NSError).code)" } ?? "none")")
    }
}

final class Strict: Lenient {
    override class var name: String { "strict" }
    override class func isNoFailure(_ error: any Error) -> Bool { false }
}

enum Trouble: Int, Error { case small = 3 }

func ask(_ judge: any Judge) {
    judge.judge("a", failed: NSError(domain: "header", code: 0))
    judge.judge("b", failed: NSError(domain: "header", code: 7))
    judge.judge("c", failed: Trouble.small)
    judge.settle?("d", later: NSError(domain: "header", code: 9))
    judge.settle?("e", later: nil)
}
