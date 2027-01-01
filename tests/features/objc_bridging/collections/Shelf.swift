import Foundation

func boxed(_ values: [Int]) -> NSArray {
    return values as NSArray
}

func boxed(_ table: [String: Double]) -> NSDictionary {
    return table as NSDictionary
}

func mixedRow(name: String, count: Int, ratio: Double) -> NSArray {
    return [name, count, ratio, [name, name], NSNull()]
}

func utf16Length(_ text: String) -> Int {
    return (text as NSString).length
}
