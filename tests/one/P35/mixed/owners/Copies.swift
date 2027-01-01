import Foundation

func useCopies() {
    let text: NSMutableString = "ab"
    let same = text.mutableCopy() as! NSMutableString
    same.append("c")
    say("\(text) \(same) \(text.copy() as! NSString)")
}
