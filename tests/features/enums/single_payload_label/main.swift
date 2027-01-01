print(describe(.ok))
print(describe(.failed("timeout")))
print(describe(.pair("a", 7)))
print(describe(.named(code: 42)))
if case .failed(detail: let d) = Outcome.failed("eof") {
    print("if:" + d)
}
