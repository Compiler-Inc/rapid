import Foundation

final class Blue_Box: NSObject {}

func shortened(_ token: NSObject) -> Bool {
    func name(_ item: NSObject) -> String {
        let value = item.classForCoder.description().replacingOccurrences(of: "_", with: "")
        return value
    }
    return name(token).hasSuffix("BlueBox")
}

func normalize(_ type: AnyClass) -> String {
    type.description().replacingOccurrences(of: "NS", with: "").uppercased()
}

print(shortened(Blue_Box()))
print(normalize(NSString.self), normalize(NSNumber.self))
