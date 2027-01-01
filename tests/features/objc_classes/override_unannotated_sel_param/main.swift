import Foundation

open class CustomResponder: NSObject {
    open override func responds(to selector: Selector) -> Bool {
        if selector == #selector(NSObject.description) {
            return true
        }
        return super.responds(to: selector)
    }
}

let obj: NSObject = CustomResponder()
print(obj.responds(to: #selector(NSObject.description)))
print(obj.responds(to: NSSelectorFromString("doesNotExistSelector")))
