import Foundation

extension String: @retroactive Error {}

struct PlainError: Error {}

func checkBridgedStringError() -> String {
    let s = "hello"
    let ns: NSString = s as NSString
    let obj: NSObject = s as NSObject
    let anyObj: AnyObject = s as AnyObject
    let copyable: any NSCopying = s as any NSCopying
    let bridgedErr: NSError = (s as any Error) as NSError
    let plainErr: NSError = PlainError() as NSError
    return "\(ns)|\(obj)|\(anyObj)|\(copyable)|\(bridgedErr.domain):\(bridgedErr.code)|\(plainErr.code)"
}
