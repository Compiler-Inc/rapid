import Foundation

func text(_ part: Substring) -> NSString { String(part) as NSString }
func digits(_ number: Int) -> NSString { String(number) as NSString }
func number(_ value: Float) -> NSNumber { Double(value) as NSNumber }
func lengths(_ words: String) -> [Int] {
    words.split(separator: " ").map { word -> Int in
        let text = String(word) as NSString
        return text.length
    }
}
