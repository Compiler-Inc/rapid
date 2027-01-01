import Foundation
enum Card { case plain(Int), joker }
let hand: [Card] = [.joker]
let a: [Card] = hand + [.other]
let b: Set<Int> = [1] + [2]
let c = 0.1 == 0.1
let d = 1 < 2.5
let e: Int = (nil as Double?) ?? 1
enum None {}
func hashed<T: Hashable>(_ type: T.Type) {}
hashed(None.self)
hashed(Card.self)
