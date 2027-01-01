import Foundation

extension RandomAccessCollection where Index == Int {
    func measure(_ width: Int) -> String {
        var stop = startIndex
        _ = formIndex(&stop, offsetBy: width, limitedBy: endIndex)
        return String(format: "%d", Int(distance(from: startIndex, to: stop)))
    }
}
