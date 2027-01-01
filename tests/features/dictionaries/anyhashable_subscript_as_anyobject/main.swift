import Foundation

func readDouble(_ info: [AnyHashable: Any]?) -> Double {
    return (info?["duration"] as AnyObject).doubleValue ?? 0.5
}

print(readDouble(["duration": NSNumber(value: 1.25)]))
print(readDouble(nil))
