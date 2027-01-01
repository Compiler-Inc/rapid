import Foundation

class Widget: NSObject {
    var selfRef: Any = self
}

let w = Widget()
print(w.selfRef is (Widget) -> () -> Widget)
