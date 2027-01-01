import Foundation

extension Engine { var power: Int { __power() + 1 } }

func run() {
    let s = Stack<NSString>()
    s.push("a")
    s.push("b")
    print(s.items.count, s.pop()! as String, Stack<NSString>.made)
    let word: NSString = "aeixo"
    print(word.vowels, word.doubled(), PlainKey)
    let e = Engine()
    e.start(withSpeed: 20)
    print(e.power, e.speed, e.gear(forSpeed: 35), Engine.kind())
    e.start(withSpeed: 1, options: [.caseInsensitive])
    print(e.speed)
}
