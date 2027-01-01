import Foundation

struct SimpleErr: Error {}

struct PayloadErr: Error {
    let msg: String
}

enum EnumErr: Error {
    case bad
    case detail(String, Int)
}

struct CustomErr: CustomNSError {
    static let errorDomain = "example.custom"
    let code: Int
    var errorCode: Int { code }
    var errorUserInfo: [String: Any] { ["kind": "custom", "n": code] }
}

@inline(never)
func simpleToNSError(_ e: SimpleErr) -> NSError { e as NSError }

@inline(never)
func payloadToNSError(_ e: PayloadErr) -> NSError { e as NSError }

@inline(never)
func enumToNSError(_ e: EnumErr) -> NSError { e as NSError }

@inline(never)
func customToNSError(_ e: CustomErr) -> NSError { e as NSError }

@inline(never)
func urlToNSError(_ e: URLError) -> NSError { e as NSError }

@inline(never)
func cocoaToNSError(_ e: CocoaError) -> NSError { e as NSError }

@inline(never)
func posixToNSError(_ e: POSIXError) -> NSError { e as NSError }

@inline(never)
func genericToNSError<T: Error>(_ e: T) -> NSError { e as NSError }

@inline(never)
func optToNSError(_ e: PayloadErr?) -> NSError? { e as NSError? }

@inline(never)
func errToNSObject(_ e: SimpleErr) -> NSObject { e as NSObject }

@inline(never)
func sendableErrToNSError(_ e: any Error & Sendable) -> NSError { e as NSError }

@inline(never)
func nsErrorToSendable(_ e: NSError) -> any Error & Sendable { e as any Error & Sendable }
