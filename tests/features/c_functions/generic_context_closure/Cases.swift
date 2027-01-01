enum VisitStep {
    case keepGoing
    case stop
}

func runCallback<Result>(
    invoke: (UnsafeMutableRawPointer, @convention(c) (UnsafeMutableRawPointer?, Int) -> Bool) -> Result,
    body: (Int) -> VisitStep
) -> Result {
    typealias Body = (Int) -> VisitStep
    return withoutActuallyEscaping(body) { escapingBody in
        withUnsafePointer(to: escapingBody) { ptr -> Result in
            invoke(UnsafeMutableRawPointer(mutating: ptr)) { raw, value in
                let step = raw!.assumingMemoryBound(to: Body.self).pointee(value)
                switch step {
                case .keepGoing: return true
                case .stop: return false
                }
            }
        }
    }
}

func collectUntilStop(_ values: [Int], stopAt: Int) -> [Int] {
    var seen: [Int] = []
    _ = runCallback(
        invoke: { ctx, fn in
            var count = 0
            for v in values {
                count += 1
                if !fn(ctx, v) { break }
            }
            return count
        },
        body: { v in
            seen.append(v)
            return v == stopAt ? .stop : .keepGoing
        }
    )
    return seen
}
