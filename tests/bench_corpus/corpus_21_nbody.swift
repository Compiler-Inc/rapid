import Darwin

struct Body {
    var x: Double
    var y: Double
    var vx: Double
    var vy: Double
    let mass: Double
}

struct Columns {
    var x: [Double]
    var y: [Double]
    var vx: [Double]
    var vy: [Double]
    var mass: [Double]

    init(_ bodies: [Body]) {
        x = bodies.map { $0.x }
        y = bodies.map { $0.y }
        vx = bodies.map { $0.vx }
        vy = bodies.map { $0.vy }
        mass = bodies.map { $0.mass }
    }

    mutating func step(dt: Double) {
        for i in x.indices {
            let cx = x[i]
            let cy = y[i]
            var ax = 0.0
            var ay = 0.0
            for j in x.indices where i != j {
                let dx = x[j] - cx
                let dy = y[j] - cy
                let r2 = dx * dx + dy * dy + 0.0625
                let scale = mass[j] / (r2 * r2.squareRoot())
                ax += dx * scale
                ay += dy * scale
            }
            vx[i] += ax * dt
            vy[i] += ay * dt
        }
        for i in x.indices {
            x[i] += vx[i] * dt
            y[i] += vy[i] * dt
        }
    }
}

// Both layouts finish every velocity update before moving any body.
func step(_ bodies: inout [Body], dt: Double) {
    for i in bodies.indices {
        var particle = bodies[i]
        var ax = 0.0
        var ay = 0.0
        for j in bodies.indices where i != j {
            let source = bodies[j]
            let dx = source.x - particle.x
            let dy = source.y - particle.y
            let r2 = dx * dx + dy * dy + 0.0625
            let scale = source.mass / (r2 * r2.squareRoot())
            ax += dx * scale
            ay += dy * scale
        }
        particle.vx += ax * dt
        particle.vy += ay * dt
        bodies[i] = particle
    }
    for i in bodies.indices {
        let particle = bodies[i]
        bodies[i].x += particle.vx * dt
        bodies[i].y += particle.vy * dt
    }
}

func system(_ size: Int) -> [Body] {
    var bodies: [Body] = []
    for i in 0..<size {
        let phase = Double(i) * 2.399963
        let radius = 1.0 + Double(i % 37) * 0.125
        let x = radius * cos(phase)
        let y = radius * sin(phase)
        let mass = Double(1 + i % 9) / 32.0
        bodies.append(Body(x: x, y: y, vx: -y * 0.2, vy: x * 0.2, mass: mass))
    }
    return bodies
}

func momentum(_ bodies: [Body]) -> (x: Double, y: Double) {
    var x = 0.0
    var y = 0.0
    for body in bodies {
        x += body.vx * body.mass
        y += body.vy * body.mass
    }
    return (x, y)
}

func mix(_ value: Double, _ other: Double, into sum: UInt64) -> UInt64 {
    precondition(abs(value - other) < 1e-9)
    let scaled = Int64((value * 100000).rounded())
    return sum &* 16777619 ^ UInt64(bitPattern: scaled)
}

@inline(never)
func integrate(_ initial: [Body], frames: Int) -> UInt64 {
    let before = momentum(initial)
    var bodies = initial
    var columns = Columns(initial)
    var result: UInt64 = 0
    for frame in 0..<frames {
        let dt = frame % 5 == 0 ? 0.001 : 0.002
        step(&bodies, dt: dt)
        columns.step(dt: dt)
        for i in bodies.indices {
            let body = bodies[i]
            result = mix(body.x, columns.x[i], into: result)
            result = mix(body.y, columns.y[i], into: result)
            result = mix(body.vx, columns.vx[i], into: result)
            result = mix(body.vy, columns.vy[i], into: result)
        }
    }
    let after = momentum(bodies)
    precondition(abs(before.x - after.x) < 1e-8)
    precondition(abs(before.y - after.y) < 1e-8)
    return result
}

let particles = system(148)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = integrate(particles, frames: 38)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
