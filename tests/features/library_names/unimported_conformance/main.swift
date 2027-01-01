func regex(_ text: String) -> String { "[" + text + "]" }

extension String {
    func enclosed() -> String { regex(self) }
}
print("abc".enclosed())
