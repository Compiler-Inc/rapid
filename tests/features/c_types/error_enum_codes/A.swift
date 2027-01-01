import AppKit
import WebKit

func isCancelled(_ e: Error) -> Bool {
    let n = e as NSError
    return n.code == NSURLErrorCancelled
}
func kind(_ code: Int) -> String {
    switch code {
    case NSURLErrorCancelled: "cancelled"
    case NSURLErrorTimedOut, NSURLErrorNotConnectedToInternet: "network"
    case NSFileNoSuchFileError: "file"
    default: "other"
    }
}
func first() -> WKError.Code { WKError.unknown }
func raw(_ c: WKError.Code) -> Int { c.rawValue }
func back(_ n: Int) -> WKError.Code? { WKError.Code(rawValue: n) }
func same(_ c: WKError.Code) -> Bool { c == .webViewInvalidated || c == WKError.webContentProcessTerminated }

// Two names for one value: the second is a constant of the enum.
func style(_ old: Bool) -> NSButton.BezelStyle { old ? .rounded : .toolbar }
