import Foundation

@objc protocol Attachable: AnyObject {
    weak var host: NSObject? { get }
}

final class Item: NSObject, Attachable {
    weak var host: NSObject?
    init(host: NSObject?) { self.host = host }
}

func isDifferentHost(_ item: Attachable?, from target: NSObject) -> Bool {
    guard let item, item.host !== target else { return false }
    return true
}

func readHost(_ item: Attachable) -> NSObject? {
    item.host
}
