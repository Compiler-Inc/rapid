protocol TokenHolder: AnyObject {
    var value: Int { get }
}

final class BoxToken: TokenHolder {
    let value: Int
    init(_ value: Int) { self.value = value }
}

func readPtr(_ p: any TokenHolder) -> OpaquePointer? {
    let key = withExtendedLifetime(p) { holder -> OpaquePointer? in
        let raw = Unmanaged.passUnretained(holder as AnyObject).toOpaque()
        return OpaquePointer(raw)
    }
    return key
}

let t = BoxToken(42)
print(readPtr(t) != nil)
