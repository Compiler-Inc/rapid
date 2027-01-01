func makeDict(_ a: String?, _ b: String?) -> [String: String] {
    let raw: [String: String?] = ["a": a, "b": b]
    return raw.compactMapValues { $0 }
}

func passInline(_ a: String?, _ b: String?) -> [String: String] {
    ["a": a, "b": b].compactMapValues { $0 }
}

print(makeDict("x", nil)["a"] ?? "-")
print(passInline(nil, "y")["b"] ?? "-")
print(passInline("z", nil).count)
