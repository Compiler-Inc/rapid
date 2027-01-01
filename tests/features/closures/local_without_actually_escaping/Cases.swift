struct CallbackBox {
    let run: ((Int) -> Step) -> Void

    init(_ run: @escaping ((Int) -> Step) -> Void) {
        self.run = run
    }
}

enum Step {
    case next
    case stop
}

func drive(_ filter: UnsafeMutableRawPointer,
           _ filterFn: @convention(c) (UnsafeMutableRawPointer?, Int, UnsafeMutablePointer<Bool>?) -> Bool,
           _ body: UnsafeMutableRawPointer,
           _ bodyFn: @convention(c) (UnsafeMutableRawPointer?, Int) -> Void) {
    var stop = false
    for value in [1, 2, 3, 4, 5] {
        if filterFn(filter, value, &stop) {
            bodyFn(body, value)
        }
        if stop { break }
    }
}

func filtered(matching filter: @escaping (Int) -> Bool) -> CallbackBox {
    CallbackBox { body in
        var shouldStop = false
        typealias FilterFn = (Int, UnsafeMutablePointer<Bool>) -> Bool
        let wrappedFilter: FilterFn = { value, stop in
            if shouldStop {
                stop.pointee = true
                return false
            }
            return filter(value)
        }
        withoutActuallyEscaping(wrappedFilter) { escFilter in
            withUnsafePointer(to: escFilter) { filterPtr in
                typealias BodyFn = (Int) -> Void
                let wrappedBody: BodyFn = { value in
                    switch body(value) {
                    case .next: break
                    case .stop: shouldStop = true
                    }
                }
                withoutActuallyEscaping(wrappedBody) { escBody in
                    withUnsafePointer(to: escBody) { bodyPtr in
                        drive(
                            UnsafeMutableRawPointer(mutating: filterPtr),
                            { ptr, value, stop in
                                ptr!.assumingMemoryBound(to: FilterFn.self).pointee(value, stop!)
                            },
                            UnsafeMutableRawPointer(mutating: bodyPtr),
                            { ptr, value in
                                ptr!.assumingMemoryBound(to: BodyFn.self).pointee(value)
                            }
                        )
                    }
                }
            }
        }
    }
}

func checkLocalTemporaryEscape() -> String {
    var out: [Int] = []
    filtered(matching: { $0 >= 2 }).run { value in
        out.append(value)
        return value == 4 ? .stop : .next
    }
    return out.map(String.init).joined(separator: ",")
}
