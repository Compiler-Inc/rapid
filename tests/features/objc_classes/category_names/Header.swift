import Foundation

@objc(M) extension NSObject { @objc func markOne() -> Int { 1 } }
extension NSObject { @objc func markTwo() -> Int { 2 } }

/* Class and category together make the same text. */
@objc(Piece) class Piece: NSObject {}
@objc(Piece_$_Half) class Half: NSObject {}
@objc(Half_$_M) extension Piece { @objc func one() { print("one") } }
extension Half { @objc func two() { print("two") } }
