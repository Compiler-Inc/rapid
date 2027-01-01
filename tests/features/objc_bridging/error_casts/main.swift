import Foundation

func showSuffix(_ label: String, _ e: NSError, _ suffix: String) {
    print("\(label): \(e.domain.hasSuffix(suffix)) \(e.code)")
}

func showExact(_ label: String, _ e: NSError) {
    print("\(label): \(e.domain) \(e.code)")
}

showSuffix("simple", simpleToNSError(SimpleErr()), ".SimpleErr")
showSuffix("payload", payloadToNSError(PayloadErr(msg: "boom")), ".PayloadErr")
showSuffix("enum1", enumToNSError(.bad), ".EnumErr")
showSuffix("enum2", enumToNSError(.detail("why", 7)), ".EnumErr")

let c = customToNSError(CustomErr(code: 42))
print("custom: \(c.domain) \(c.code) \(c.userInfo["kind"] as? String ?? "nil") \(c.userInfo["n"] as? Int ?? -1)")

showExact("url", urlToNSError(URLError(.badURL)))
showExact("cocoa", cocoaToNSError(CocoaError(.fileNoSuchFile)))
showExact("posix", posixToNSError(POSIXError(.ENOENT)))

showSuffix("gen_simple", genericToNSError(SimpleErr()), ".SimpleErr")
showSuffix("gen_payload", genericToNSError(PayloadErr(msg: "g")), ".PayloadErr")
showExact("gen_custom", genericToNSError(CustomErr(code: 9)))
showExact("gen_url", genericToNSError(URLError(.timedOut)))

let orig = NSError(domain: "orig.domain", code: 123)
let genOrig = genericToNSError(orig)
print("gen_orig: \(genOrig === orig) \(genOrig.domain) \(genOrig.code)")

if let o1 = optToNSError(PayloadErr(msg: "opt")) {
    showSuffix("opt_some", o1, ".PayloadErr")
} else {
    print("opt_some: nil")
}
print("opt_nil: \(optToNSError(nil) == nil)")
print("as_nsobj: \(errToNSObject(SimpleErr()) is NSError)")

showExact("sendable", sendableErrToNSError(CustomErr(code: 5)))
let back = nsErrorToSendable(orig) as NSError
print("back: \(back === orig) \(back.domain) \(back.code)")
