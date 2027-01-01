import Foundation

struct DetailError: Error, CustomStringConvertible {
    let message: String
    let code: Int
    var description: String { "\(message):\(code)" }
}

struct Validated {
    let bytes: ArraySlice<UInt8>

    @inline(never)
    init(bytes: ArraySlice<UInt8>) throws {
        self.bytes = bytes
        guard self.bytes.allSatisfy({ $0 < 128 }) else {
            throw DetailError(message: "invalid", code: 42)
        }
    }
}

@inline(never)
func throwGeneric<E: Error>(_ e: E) throws {
    throw e
}

@inline(never)
func throwNSError(_ code: Int) throws {
    let err = NSError(domain: "sample.domain", code: code, userInfo: nil)
    throw err
}

@inline(never)
func rethrowNSError(_ code: Int) throws {
    do {
        try throwNSError(code)
    } catch {
        let ns = error as NSError
        print("nserror-detail", ns.domain, ns.code)
        throw error
    }
}
