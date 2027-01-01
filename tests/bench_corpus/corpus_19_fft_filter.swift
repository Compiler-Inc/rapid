import Darwin

struct Complex {
    var real: Double
    var imag: Double

    static func + (a: Complex, b: Complex) -> Complex {
        Complex(real: a.real + b.real, imag: a.imag + b.imag)
    }

    static func - (a: Complex, b: Complex) -> Complex {
        Complex(real: a.real - b.real, imag: a.imag - b.imag)
    }

    static func * (a: Complex, b: Complex) -> Complex {
        let r = a.real * b.real - a.imag * b.imag
        let i = a.real * b.imag + a.imag * b.real
        return Complex(real: r, imag: i)
    }
}

struct Transform {
    let length: Int
    var permutation: [Int] = []
    var roots: [Complex] = []

    init(length: Int) {
        precondition(length > 1 && length & (length - 1) == 0)
        self.length = length
        var index = 0
        for _ in 0..<length {
            permutation.append(index)
            var bit = length / 2
            while index & bit != 0 {
                index ^= bit
                bit >>= 1
            }
            index ^= bit
        }
        for j in 0..<(length / 2) {
            let angle = -2.0 * Double.pi * Double(j) / Double(length)
            roots.append(Complex(real: cos(angle), imag: sin(angle)))
        }
    }

    func apply(_ signal: inout [Complex], inverse: Bool) {
        for i in permutation.indices {
            let j = permutation[i]
            if i < j { signal.swapAt(i, j) }
        }
        var width = 2
        while width <= length {
            let half = width / 2
            let step = length / width
            for offset in 0..<half {
                var w = roots[offset * step]
                if inverse { w.imag = -w.imag }
                var i = offset
                while i < length {
                    let a = signal[i]
                    let b = signal[i + half] * w
                    signal[i] = a + b
                    signal[i + half] = a - b
                    i += width
                }
            }
            width *= 2
        }
        if inverse {
            let scale = 1.0 / Double(length)
            for i in signal.indices {
                signal[i].real *= scale
                signal[i].imag *= scale
            }
        }
    }
}

func waveform(_ count: Int) -> [Double] {
    var signal: [Double] = []
    for i in 0..<count {
        let t = Double(i)
        let chirp = sin(t * 0.017 + t * t * 0.000002)
        signal.append(chirp + 0.3 * cos(1.87 * t) + 0.1 * sin(0.211 * t))
    }
    return signal
}

// Overlap-add convolution. Frames have zero padding, so the inverse
// transform produces a linear convolution instead of a circular one.
@inline(never)
func filter(_ input: [Double], length: Int) -> UInt64 {
    let plan = Transform(length: length)
    let taps = 65
    let block = length - taps + 1
    let zero = Complex(real: 0.0, imag: 0.0)
    var kernel = [Complex](repeating: zero, count: length)
    for i in 0..<taps {
        let phase = Double(i) * 2.0 * Double.pi / Double(taps - 1)
        kernel[i].real = (1.0 - cos(phase)) / Double(taps - 1)
    }
    let weights = kernel
    plan.apply(&kernel, inverse: false)
    var output = [Double](repeating: 0, count: input.count + taps - 1)
    var start = 0
    while start < input.count {
        let size = min(block, input.count - start)
        var frame = [Complex](repeating: zero, count: length)
        for i in 0..<size { frame[i].real = input[start + i] }
        plan.apply(&frame, inverse: false)
        for i in frame.indices { frame[i] = frame[i] * kernel[i] }
        plan.apply(&frame, inverse: true)
        for i in 0..<(size + taps - 1) {
            output[start + i] += frame[i].real
        }
        start += size
    }

    var digest: UInt64 = 21
    for i in output.indices {
        if i % 113 == 0 {
            var direct = 0.0
            for j in 0..<taps where i >= j && i - j < input.count {
                direct += weights[j].real * input[i - j]
            }
            precondition(abs(output[i] - direct) < 1e-8)
        }
        let sample = Int64((output[i] * 10000).rounded())
        digest = digest &* 257 ^ UInt64(bitPattern: sample)
    }
    return digest
}

let signal = waveform(128003)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = filter(signal, length: 1024)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
