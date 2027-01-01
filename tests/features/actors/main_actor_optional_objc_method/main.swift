import Foundation

@MainActor @objc protocol Callback: AnyObject {
    @objc optional func compute(_ x: Int) -> Int
}

@MainActor final class FullImpl: NSObject, Callback {
    func compute(_ x: Int) -> Int { x * 2 + 1 }
}

@MainActor final class EmptyImpl: NSObject, Callback {}

@MainActor func methodValue(_ c: Callback) -> (@MainActor (Int) -> Int)? {
    return c.compute
}

@MainActor func callAll(_ c: Callback) -> Int {
    let fn: (@MainActor (Int) -> Int)? = c.compute
    let a = c.compute?(3) ?? -1
    let b = fn?(4) ?? -2
    let d = methodValue(c)?(5) ?? -3
    return a * 100 + b * 10 + d
}

func run() {
    MainActor.assumeIsolated {
        print(callAll(FullImpl()))
        print(callAll(EmptyImpl()))
    }
}

run()
