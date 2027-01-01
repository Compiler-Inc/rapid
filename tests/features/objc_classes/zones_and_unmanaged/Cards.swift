import Foundation

class Card: NSObject, NSCopying, NSMutableCopying {
    var title: String
    init(title: String) { self.title = title }

    func copy(with zone: NSZone? = nil) -> Any { Card(title: title + " copy") }
    func mutableCopy(with zone: NSZone?) -> Any { Card(title: title + " mutable copy") }

    @objc func lent(_ other: Unmanaged<NSString>) -> Unmanaged<NSString>? {
        other.takeUnretainedValue().length > 3 ? other : nil
    }

    @objc func region() -> Unmanaged<CFString> { Unmanaged.passUnretained("region" as CFString) }
}

@objc protocol Lending {
    func give(_ value: Unmanaged<AnyObject>?, in zone: NSZone?) -> Unmanaged<CFArray>?
    var held: Unmanaged<NSURL>? { get }
}

func isLending(_ value: Any) -> Bool { value is any Lending }

func canCopy(_ value: Any) -> Bool { value is any NSCopying }

func copied(_ card: Card) -> [String] {
    [(card.copy() as! Card).title, (card.mutableCopy() as! Card).title]
}
