import Foundation

let key = NSAttributedStringKey("custom")
print(key.rawValue)
let mode: RunLoopMode = .commonModes
print(mode == RunLoopMode.defaultRunLoopMode)
