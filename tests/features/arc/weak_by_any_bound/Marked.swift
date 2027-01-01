import Foundation

@objc protocol Marked {
    var mark: Int { get }
}

final class Label: NSObject, Marked {
    var mark = 8
}

/* Only classes conform to a protocol of Objective-C. */
func markLater(_ marked: any Marked) -> () -> Int {
    weak var seen: (any Marked)? = marked
    return { seen?.mark ?? -1 }
}

func markCaptured(_ marked: any Marked) -> () -> Int {
    { [weak marked] in marked?.mark ?? -1 }
}
