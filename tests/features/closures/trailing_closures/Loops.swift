func times(_ count: Int, _ body: (Int) -> Void) {
    var index = 0
    while index < count {
        body(index * 3)
        index += 1
    }
}

func choose(_ flag: Bool, yes: () -> String, no: () -> String) -> String {
    return flag ? yes() : no()
}

func combine(_ left: Double, _ right: Int8, using merge: (Double, Int8) -> Double) -> Double {
    return merge(left, right) + 0.5
}

func keep(_ numbers: [Int], where test: (Int) -> Bool) -> [Int] {
    var result: [Int] = []
    for number in numbers {
        if test(number) {
            result.append(number)
        }
    }
    return result
}
