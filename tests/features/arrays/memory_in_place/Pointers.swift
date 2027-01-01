struct Row {
    var number: Int
    var text: String
}

func raise(_ p: UnsafeMutablePointer<Int>, _ count: Int) {
    for i in 0..<count { p[i] += 1 }
    p.pointee *= 10
    p[1] = 7
}

func change(_ p: UnsafeMutablePointer<Row>) -> String {
    p.pointee.number += 4
    p[1].text = "z"
    p[1].text += "y"
    return p.pointee.text + "\(p[0].number)"
}

func shift<T>(_ p: UnsafeMutablePointer<T>, _ value: T) {
    p[1] = p.pointee
    p.pointee = value
}
