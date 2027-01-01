func emptied(_ queue: some Queue<Int>) -> [Int] {
    var local = queue
    var result: [Int] = []
    while let value = local.pop() {
        result.append(value)
    }
    return result
}

func fill(_ queue: inout any Queue<Int>, with values: [Int]) {
    for value in values {
        queue.push(value)
    }
}

func makeQueue(stacked: Bool) -> any Queue<Int> {
    if stacked {
        return TallStack()
    }
    return Fifo<Int>()
}

func firstWord(_ queue: any Queue<String>) -> String {
    var local = queue
    return local.pop() ?? "silence"
}
