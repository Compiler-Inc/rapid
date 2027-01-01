import Foundation

let first = Coin(cents: 25, mint: "west")
let twin = Coin(cents: 25, mint: "west")
let other = Coin(cents: 25, mint: "north")
print(first, first.description, first.hash)
print(first == twin, first === twin, first == other, first.isEqual("west"), first.isEqual(nil))
let purse = Purse(coins: [other, first, Coin(cents: -5, mint: ""), twin])
print(purse.listed(), purse.distinct)
print(purse.position(of: twin) ?? -1, purse.position(of: Coin(cents: 1, mint: "x")) ?? -1, purse.countOccurrences(of: twin))
print((purse.coins as NSArray).index(of: twin), NSDictionary(object: "found", forKey: "k" as NSString).object(forKey: "k") ?? "none")
