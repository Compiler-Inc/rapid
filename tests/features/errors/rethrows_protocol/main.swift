let okResult: Result<Int, Never> = .success(10)
print("result-never", okResult.rethrowGet())

let errResult: Result<Int, Fault> = .failure(Fault(code: 3))
print("result-fault", caught { try errResult.rethrowGet() })
print("result-rethrow-error", caught { try errResult.rethrowError() })

let anyErrResult: Result<Int, any Error> = .failure(Fault(code: 4))
print("result-any", caught { try anyErrResult.rethrowGet() })

print("plain", Plain(value: 2).rethrowGet())
print("failing", caught { try Failing(code: 5).rethrowGet() })
print("infallible", Infallible(value: 6).rethrowGet())

print("box-never", Box<Int, Never>(result: .success(8)).rethrowGet())
print("box-fault", caught { try Box<Int, Fault>(result: .failure(Fault(code: 11))).rethrowGet() })

print("nested-never", Outer<Int>.Inner<Never>(result: .success(12)).rethrowGet())
print("nested-fault", caught { try Outer<Int>.Inner<Fault>(result: .failure(Fault(code: 13))).rethrowGet() })

print("cond", Conditional(value: 14).rethrowGet())
print("default", UsesDefault().run())
print("override", caught { try OverridesThrowing().run() })

print("init-plain", PlainInit.make(15).value)
print("init-throw", caught { try ThrowingInit.make(-2).value })

print("class-plain", PlainChild(16).rethrowGet())
print("class-never", NeverChild(.success(17)).rethrowGet())
print("class-fault", caught { try FaultChild(.failure(Fault(code: 18))).rethrowGet() })

print("sub-plain", SubPlain(value: 19).rethrowGet())
print("forward-never", forward(okResult))
print("forward-fault", caught { try forward(errResult) })
print("sendable-never", forwardSendable(okResult))
print("opaque-never", forwardOpaque(okResult))
print("opaque-fault", caught { try forwardOpaque(errResult) })
