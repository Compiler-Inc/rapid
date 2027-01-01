import Foundation

typealias Change = @convention(block) (Int, String) -> String
typealias Compare = @convention(c) (Int32, Int32) -> Int32

func block(_ prefix: String) -> Change { { number, text in "\(prefix)\(number)\(text)" } }
func closure(_ block: @escaping Change) -> (Int, String) -> String { block }
func compare() -> Compare { { a, b in a < b ? -1 : a > b ? 1 : 0 } }
func maybe(_ give: Bool, _ work: @escaping () -> Void) -> (@convention(block) () -> Void)? { give ? work : nil }
func sorted(_ numbers: [Int]) -> [Int] {
    (numbers.map { NSNumber(value: $0) } as NSArray).sortedArray(comparator: { a, b in
        (a as! NSNumber).compare(b as! NSNumber)
    }) as! [Int]
}
func texts(_ all: NSArray) -> [String] {
    var out: [String] = []
    all.enumerateObjects { object, index, stop in
        out.append("\(index)\(object)")
        if index == 1 { stop.pointee = true }
    }
    return out
}
