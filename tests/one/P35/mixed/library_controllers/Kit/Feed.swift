import Foundation

/// Nothing here says @objc: the protocol of the header does.
open class Feed: NSObject, NSCacheDelegate {
    public var seen: [String] = []
    open func cache(_ cache: NSCache<AnyObject, AnyObject>, willEvictObject obj: Any) { seen.append("kit \(obj)") }
    open override var description: String { "feed \(seen.count)" }
    public func ask(_ cache: NSCache<NSString, NSNumber>) {
        cache.delegate = self
        cache.setObject(4, forKey: "k")
        cache.removeAllObjects()
    }
}
