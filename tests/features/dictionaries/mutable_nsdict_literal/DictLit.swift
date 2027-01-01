import Foundation

func checkMutableDict() -> String {
    let d: NSMutableDictionary = [
        "first": 1,
        "nested": ["inner": 2],
    ]
    d["added"] = 3
    let v = d["added"] as? Int ?? -1
    return "\(type(of: d)) \(d.count) \(v)"
}
