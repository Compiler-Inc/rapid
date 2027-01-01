import Darwin

struct Raster {
    let width: Int
    let height: Int
    var pixels: [Double]

    init(width: Int, height: Int) {
        self.width = width
        self.height = height
        pixels = Array(repeating: 0.0, count: width * height)
    }

    subscript(x: Int, y: Int) -> Double {
        get { pixels[y * width + x] }
        set { pixels[y * width + x] = newValue }
    }
}

struct Gaussian {
    let radius: Int
    var weights: [Double] = []

    init(radius: Int, sigma: Double) {
        self.radius = radius
        var total = 0.0
        for i in (-radius)...radius {
            let distance = Double(i) / sigma
            let weight = exp(-0.5 * distance * distance)
            weights.append(weight)
            total += weight
        }
        for i in weights.indices { weights[i] /= total }
    }

    // Reflect about the outer pixel edges instead of padding with black.
    func reflect(_ p: Int, _ extent: Int) -> Int {
        if p < 0 { return -1 - p }
        if p >= extent { return 2 * extent - p - 1 }
        return p
    }

    func offsets(_ width: Int) -> [Int] {
        var table: [Int] = []
        for p in (-radius)..<(width + radius) { table.append(reflect(p, width)) }
        return table
    }

    // Each pass reads contiguous rows and writes a transpose. Two passes
    // restore the input orientation without a strided convolution loop.
    func pass(_ input: Raster) -> Raster {
        let positions = offsets(input.width)
        var output = Raster(width: input.height, height: input.width)
        for y in 0..<input.height {
            let row = y * input.width
            for x in 0..<input.width {
                var sum = 0.0
                for k in weights.indices {
                    sum += weights[k] * input.pixels[row + positions[x + k]]
                }
                output[y, x] = sum
            }
        }
        return output
    }

    func reference(_ input: Raster, x: Int, y: Int) -> Double {
        var total = 0.0
        for i in weights.indices {
            let row = reflect(y + i - radius, input.height)
            for j in weights.indices {
                let column = reflect(x + j - radius, input.width)
                total += input[column, row] * weights[i] * weights[j]
            }
        }
        return total
    }

    func apply(_ image: Raster) -> Raster {
        precondition(radius < min(image.width, image.height))
        let output = pass(pass(image))
        for x in [0, 1, image.width / 2, image.width - 1] {
            for y in [0, image.height / 3, image.height - 2] {
                let expected = reference(image, x: x, y: y)
                precondition(abs(expected - output[x, y]) < 1e-7)
            }
        }
        return output
    }
}

func texture(width: Int, height: Int) -> Raster {
    var image = Raster(width: width, height: height)
    var random: UInt32 = 371
    for y in 0..<height {
        for x in 0..<width {
            random = random &* 1664525 &+ 1013904223
            let noise = Int(random >> 27)
            let grid = ((x / 13) ^ (y / 17)) & 1
            let gradient = (x + y) % 87
            image[x, y] = Double(grid * 128 + gradient + noise)
        }
    }
    return image
}

@inline(never)
func pyramid(_ image: Raster) -> UInt64 {
    var current = image
    var digest: UInt64 = 0
    for radius in [2, 4, 7, 3] {
        let kernel = Gaussian(radius: radius, sigma: Double(radius) / 2.0)
        let next = kernel.apply(current)
        for i in current.pixels.indices {
            let difference = current.pixels[i] - next.pixels[i]
            let detail = Int64((difference * 16.0).rounded())
            digest = digest &* 65599 ^ UInt64(bitPattern: detail)
        }
        current = next
    }
    return digest
}

let image = texture(width: 319, height: 211)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = pyramid(image)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
