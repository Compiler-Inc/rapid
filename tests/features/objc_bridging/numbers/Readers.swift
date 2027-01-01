import Foundation

func views(of number: NSNumber) -> String {
    return "\(number.intValue) \(number.doubleValue) \(number.boolValue) \(number.stringValue)"
}

func exact(_ number: NSNumber) -> String {
    let byte = (number as? Int8).map { "\($0)" } ?? "no"
    let whole = (number as? Int).map { "\($0)" } ?? "no"
    let real = (number as? Double).map { "\($0)" } ?? "no"
    let flag = (number as? Bool).map { "\($0)" } ?? "no"
    return "\(byte) \(whole) \(real) \(flag)"
}

func largest(_ numbers: [NSNumber]) -> NSNumber? {
    return numbers.max { $0.compare($1) == .orderedAscending }
}
