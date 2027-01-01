import Foundation

func kinds(in row: NSArray) -> [String] {
    var result: [String] = []
    for element in row {
        if let text = element as? String {
            result.append("text " + text)
        } else if let number = element as? Int {
            result.append("int \(number)")
        } else if let number = element as? Double {
            result.append("double \(number)")
        } else if let list = element as? [String] {
            result.append("list \(list.count)")
        } else {
            result.append(element is NSNull ? "null" : "other")
        }
    }
    return result
}

func total(_ dictionary: NSDictionary) -> Double {
    guard let table = dictionary as? [String: Double] else { return -1 }
    return table.values.reduce(0, +)
}

func middle(of text: NSString) -> String {
    let start = text.length / 3
    return text.substring(with: NSRange(location: start, length: text.length - 2 * start))
}
