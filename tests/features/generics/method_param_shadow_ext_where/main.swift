let okSource = Stream<Int, Never>(outcome: .success(3))
let negSource = Stream<Int, Never>(outcome: .success(-1))

let a = forward(okSource, .success("hi"))
let b = forward(okSource, Result<String, any Error>.failure(SampleError.boom))
let c = checked(okSource)
let d = checked(negSource)
let e = plain(okSource)

func label<T>(_ r: Result<T, any Error>) -> String {
    switch r {
    case .success(let v): return "ok(\(v))"
    case .failure: return "err"
    }
}

func labelTyped(_ r: Result<Int, SampleError>) -> String {
    switch r {
    case .success(let v): return "ok(\(v))"
    case .failure(.boom): return "boom"
    }
}

print(label(a.read()), label(b.read()), labelTyped(c.read()), labelTyped(d.read()), e.read().get())
