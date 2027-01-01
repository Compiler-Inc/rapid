struct Pair {
    var real: Double
    var imag: Double
}

@inline(never)
func mutateBuffer(_ buf: inout [Pair]) {
    buf[0].real = 99.0
    buf[1].real = 88.0
    var i = 0
    while i < buf.count {
        buf[i] = Pair(real: buf[i].real + 1.0, imag: buf[i].imag)
        i += 1
    }
}

@inline(never)
func verifySnapshot(_ input: [Double], length: Int) -> Double {
    var kernel = [Pair](repeating: Pair(real: 0.0, imag: 0.0), count: length)
    for i in 0..<8 {
        kernel[i].real = Double(i + 1) * 0.25
    }
    let snapshot = kernel
    mutateBuffer(&kernel)

    var total = 0.0
    var outer = 0
    while outer < 4 {
        var acc = 0.0
        for j in 0..<8 where outer >= 0 && j < input.count {
            acc += snapshot[j].real * input[j]
        }
        total += acc
        outer += 1
    }
    return total + kernel[0].real
}

let input = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0]
let result = verifySnapshot(input, length: 16)
print(Int((result * 100.0).rounded()))
