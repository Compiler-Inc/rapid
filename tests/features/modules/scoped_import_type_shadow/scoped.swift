import class Foundation.Thread
import struct OtherKit.Widget
import MyCore

func scopedTypes() -> String {
    Thread.sleep(forTimeInterval: 0.0)
    return "\(Widget.origin()) \(coreValue())"
}
