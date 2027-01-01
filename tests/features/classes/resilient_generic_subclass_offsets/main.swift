import Foundation

open class GenSubEncoder<T>: JSONEncoder {
    public var onFinish: () -> Void = {}
    public var item: T? = nil
    public var plain: Int = 0
}

open class GenSubEncoder2<T>: JSONEncoder {
    public var onFinish: () -> Void = {}
    public var plain: Int = 0
    public var item: T
    public init(item: T) {
        self.item = item
        super.init()
    }
}

var fired = 0
let e1 = GenSubEncoder<String>()
e1.onFinish = { fired += 1 }
e1.item = "hello"
e1.plain = 42
e1.onFinish()

let e2 = GenSubEncoder2<Int>(item: 7)
e2.onFinish = { fired += 10 }
e2.plain = 99
e2.onFinish()

let data = try! e1.encode(["k": e1.item!])
print("\(fired)|\(e1.item!)|\(e1.plain)|\(e2.item)|\(e2.plain)|\(String(data: data, encoding: .utf8)!)")
