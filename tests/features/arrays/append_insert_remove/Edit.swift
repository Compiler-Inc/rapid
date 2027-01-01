func edited(_ numbers: [Int]) -> [Int] {
    var out = numbers
    out.append(contentsOf: [70, -80])
    out += [90]
    out[0] = 1000
    out.swapAt(1, 2)
    let last = out.removeLast()
    out.insert(last * 2, at: 0)
    return out
}

func busyDay() -> Queue {
    var queue = Queue()
    queue.join("ann")
    queue.join("ben")
    queue.cutIn("carla with a rather long name", at: 1)
    queue.join("dan")
    return queue
}

func trimmed(_ values: [Double]) -> [Double] {
    var out = values
    out.removeAll { $0 < 0 }
    out.removeSubrange(1..<3)
    out.reverse()
    return out
}
