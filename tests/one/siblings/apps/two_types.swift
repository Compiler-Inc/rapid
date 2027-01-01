import Foundation
// Two imported types are called Scanner. The initializer says which one is meant.
func run() { print(Scanner(text: "a", at: 2).text, Scanner(string: "12 b").scanInt() ?? 0) }
