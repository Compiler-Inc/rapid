import Foundation
func string(_ x: String?) -> NSString {
    switch x {
    case nil: return "nil"
    case let item as NSString: return item
    }
}
print(string("ok"), string(nil))
