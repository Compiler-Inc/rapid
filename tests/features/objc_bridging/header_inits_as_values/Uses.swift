import Foundation

func names(_ all: [String]) -> [NSString] { all.map(NSString.init(string:)) }
func numbers(_ all: [Int]) -> [NSNumber] { all.map(NSNumber.init(value:)) }
func patterns(_ all: [String]) throws -> [Int] {
    let make: (String, NSRegularExpression.Options) throws -> NSRegularExpression = NSRegularExpression.init(pattern:options:)
    return try all.map { try make($0, []).numberOfCaptureGroups }
}
func predicates(_ all: [Bool]) -> [String] { all.map(NSPredicate.init(value:)).map(\.predicateFormat) }
func urls(_ all: [String]) -> [String?] { all.compactMap(NSURL.init(string:)).map(\.host) }
