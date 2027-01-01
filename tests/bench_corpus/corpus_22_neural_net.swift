import Darwin

struct Example {
    let features: [Double]
    let label: Double
}

struct Layer {
    let inputs: Int
    let outputs: Int
    var weights: [Double]
    var bias: [Double]

    init(inputs: Int, outputs: Int, seed: UInt32) {
        self.inputs = inputs
        self.outputs = outputs
        var state = seed
        var coefficients: [Double] = []
        for _ in 0..<(inputs * outputs) {
            state = state &* 1664525 &+ 1013904223
            let value = Double(state >> 16) / 65536.0 - 0.5
            coefficients.append(value)
        }
        weights = coefficients
        bias = Array(repeating: 0.0, count: outputs)
    }

    func forward(_ input: [Double]) -> [Double] {
        var activation = bias
        for j in 0..<outputs {
            let row = j * inputs
            var value = bias[j]
            for k in 0..<inputs { value += weights[row + k] * input[k] }
            activation[j] = tanh(value)
        }
        return activation
    }

    // Propagate through the old weights before applying each gradient step.
    mutating func backward(_ input: [Double], output: [Double],
                           gradient: [Double], rate: Double) -> [Double] {
        var upstream = [Double](repeating: 0.0, count: inputs)
        for j in 0..<outputs {
            let delta = gradient[j] * (1.0 - output[j] * output[j])
            let row = j * inputs
            for k in 0..<inputs {
                upstream[k] += weights[row + k] * delta
                weights[row + k] -= rate * delta * input[k]
            }
            bias[j] -= rate * delta
        }
        return upstream
    }
}

struct Classifier {
    var hidden = Layer(inputs: 6, outputs: 12, seed: 57)
    var output = Layer(inputs: 12, outputs: 1, seed: 137)

    func predict(_ x: [Double]) -> Double {
        output.forward(hidden.forward(x))[0]
    }

    func loss(_ example: Example) -> Double {
        let residual = predict(example.features) - example.label
        return residual * residual * 0.5
    }

    mutating func train(_ example: Example, rate: Double) {
        let x = example.features
        let h = hidden.forward(x)
        let y = output.forward(h)
        let error = [y[0] - example.label]
        let gradient = output.backward(h, output: y, gradient: error, rate: rate)
        _ = hidden.backward(x, output: h, gradient: gradient, rate: rate)
    }

    func checkGradient(_ example: Example) {
        let epsilon = 0.00001
        var plus = self
        var minus = self
        plus.hidden.weights[3] += epsilon
        minus.hidden.weights[3] -= epsilon
        let numeric = (plus.loss(example) - minus.loss(example)) / (2.0 * epsilon)
        var stepped = self
        stepped.train(example, rate: 0.01)
        let observed = (hidden.weights[3] - stepped.hidden.weights[3]) / 0.01
        precondition(abs(numeric - observed) < 1e-7)
    }
}

func trainingSet(_ size: Int) -> [Example] {
    var random: UInt32 = 137
    var data: [Example] = []
    for _ in 0..<size {
        random = random &* 1664525 &+ 1013904223
        let x = Double(random & 65535) / 32768.0 - 1.0
        let y = Double(random >> 16) / 32768.0 - 1.0
        let label = x * x + y * y < 0.52 ? 1.0 : -1.0
        let features = [x, y, x * y, x * x, y * y, x - y]
        data.append(Example(features: features, label: label))
    }
    return data
}

@inline(never)
func classify(_ data: [Example]) -> UInt64 {
    var net = Classifier()
    net.checkGradient(data[17])
    let split = data.count * 4 / 5
    let holdout = data[split...]
    var firstLoss = 0.0
    for sample in holdout { firstLoss += net.loss(sample) }
    var result: UInt64 = 11
    for epoch in 0..<16 {
        let rate = 0.025 / (1.0 + 0.1 * Double(epoch))
        for index in 0..<split {
            let sample = data[(index + epoch * 67) % split]
            net.train(sample, rate: rate)
        }
        var loss = 0.0
        var correct = 0
        for sample in holdout {
            let predicted = net.predict(sample.features)
            if predicted * sample.label > 0 { correct += 1 }
            let error = predicted - sample.label
            loss += error * error * 0.5
        }
        if epoch == 15 { precondition(loss < firstLoss && correct * 5 > holdout.count * 4) }
        result = result &* 65537 ^ UInt64((loss * 10000).rounded())
        result = result &* 257 ^ UInt64(correct)
    }
    return result
}

let examples = trainingSet(1100)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = classify(examples)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
