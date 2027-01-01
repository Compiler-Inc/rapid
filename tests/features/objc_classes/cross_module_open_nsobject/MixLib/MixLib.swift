import Foundation

public struct Payload: Codable, Equatable {
    public var id: Int
    public var tags: [String]
    public init(id: Int, tags: [String]) {
        self.id = id
        self.tags = tags
    }
}

public func encodeSorted(_ p: Payload) throws -> String {
    let e = JSONEncoder()
    e.outputFormatting = [.sortedKeys]
    return String(data: try e.encode(p), encoding: .utf8)!
}

open class BaseObj: NSObject {
    @objc public dynamic var count: Int
    public init(count: Int) {
        self.count = count
        super.init()
    }
    @objc open func doubled() -> Int { count * 2 }
}
