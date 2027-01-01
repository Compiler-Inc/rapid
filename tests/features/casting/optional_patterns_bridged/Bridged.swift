// A pattern casts between values and the objects that Objective-C sees of them, under an Optional as well.
import Foundation
enum Failure: Error { case low, high(Int) }
func array(_ x: NSArray?) -> String { if case let a as [Int] = x { "array \(a)" } else { "none" } }
func dictionary(_ x: NSDictionary?) -> String { if case let d as [String: Int] = x { "dictionary \(d["a"] ?? 0)" } else { "none" } }
func set(_ x: NSSet?) -> String { if case let s as Set<String> = x { "set \(s.sorted())" } else { "none" } }
func date(_ x: NSDate?) -> String { if case let d as Date = x { "date \(d.timeIntervalSince1970)" } else { "none" } }
func toArray(_ x: [Int]?) -> Int { if case let a as NSArray = x { a.count } else { -1 } }
func toDictionary(_ x: [String: Int]?) -> Int { if case let d as NSDictionary = x { d.count } else { -1 } }
func toSet(_ x: Set<String>?) -> Int { if case let s as NSSet = x { s.count } else { -1 } }
func toDate(_ x: Date?) -> Double { if case let d as NSDate = x { d.timeIntervalSince1970 } else { -1 } }
func failure(_ x: (any Error)?) -> String {
    switch x {
    case let f as Failure: "failure \(f)"
    case let e?: "error \((e as NSError).code)"
    case nil: "nil"
    }
}
func fromError(_ x: NSError?) -> String { if case let f as Failure = x { "failure \(f)" } else { "none" } }
func isObject(_ x: [Int]?) -> Bool { if case is NSArray = x { true } else { false } }
func any(_ x: Any?) -> String {
    switch x {
    case let a as [Int]: "ints \(a.count)"
    case let a as NSArray: "array \(a.count)"
    case let d as Date: "date \(d.timeIntervalSince1970)"
    default: "other"
    }
}
