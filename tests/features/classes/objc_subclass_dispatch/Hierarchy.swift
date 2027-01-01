import CoreGraphics
import Foundation

open class Device: NSObject {
    var label: String
    var count: Int

    required public init(label: String) {
        self.label = label
        self.count = 1
        super.init()
    }

    open func describe() -> String {
        "\(label)#\(count)"
    }

    open func bump(_ delta: Int) -> Int {
        count += delta
        return count
    }

    @objc open func tag() -> String {
        "dev:\(label)"
    }

    @objc open dynamic func status() -> String {
        "ok:\(count)"
    }

    open class func kind() -> String {
        "Device"
    }
}

open class Meter: Device {
    var scale: Int = 2

    required public init(label: String) {
        super.init(label: label)
    }

    open override func describe() -> String {
        "meter(\(super.describe())*\(scale))"
    }

    open override func bump(_ delta: Int) -> Int {
        super.bump(delta * scale)
    }

    open override func tag() -> String {
        "m/\(super.tag())"
    }

    @objc open dynamic override func status() -> String {
        "m-\(super.status())"
    }

    open override class func kind() -> String {
        "\(super.kind())>Meter"
    }
}

class SmartMeter: Meter {
    var offset: Int = 5

    required init(label: String) {
        super.init(label: label)
        self.scale = 3
    }

    override func describe() -> String {
        "smart[\(super.describe())+\(offset)]"
    }

    override func bump(_ delta: Int) -> Int {
        super.bump(delta) + offset
    }

    override func tag() -> String {
        "s/\(super.tag())"
    }

    @objc dynamic override func status() -> String {
        "s-\(super.status())"
    }

    override class func kind() -> String {
        "\(super.kind())>Smart"
    }
}

@objcMembers
class Inspector: NSObject {
    var frame: CGRect = CGRect(x: 1, y: 2, width: 3, height: 4)
    var key: URLResourceKey = .nameKey
    var optKey: URLResourceKey? = nil

    func check(_ cond: @autoclosure () -> Bool) -> Bool {
        cond()
    }

    func flip(_ flag: UnsafeMutablePointer<ObjCBool>) {
        flag.pointee = ObjCBool(!flag.pointee.boolValue)
    }

    func area(_ rect: UnsafePointer<CGRect>) -> Int {
        Int(rect.pointee.width * rect.pointee.height)
    }

    func report() -> String {
        "\(Int(frame.width))x\(Int(frame.height)):\(key.rawValue):\(optKey?.rawValue ?? "nil")"
    }

    class func title() -> String {
        "Inspector"
    }
}

class Holder<T>: NSObject {
    var item: T
    init(_ item: T) {
        self.item = item
        super.init()
    }

    func read() -> T {
        item
    }

    class func flavor() -> String {
        "Holder"
    }
}

class IntHolder: Holder<Int> {
    override func read() -> Int {
        super.read() + 10
    }

    override class func flavor() -> String {
        "\(super.flavor())<Int>"
    }
}

@objc(CustomNamedBox)
class RenamedBox: NSObject {
    var value: Int
    init(_ value: Int) {
        self.value = value
        super.init()
    }

    func compute() -> Int {
        value * 2
    }
}

class RenamedSubBox: RenamedBox {
    override func compute() -> Int {
        super.compute() + 1
    }
}

class CustomDecoder: JSONDecoder, @unchecked Sendable {
    override var dateDecodingStrategy: JSONDecoder.DateDecodingStrategy {
        get { super.dateDecodingStrategy }
        set { super.dateDecodingStrategy = newValue }
    }

    override func decode<T: Decodable>(_ type: T.Type, from data: Data) throws -> T {
        try super.decode(type, from: data)
    }
}
