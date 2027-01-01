private struct Secret { let code: Int; fileprivate func show() -> Int { let c = code; return c } }
private func hidden(_ s: Secret) -> Int { let v = s.show(); return v }
@main struct M { static func main() { let s = Secret(code: 7); print(hidden(s)) } }
