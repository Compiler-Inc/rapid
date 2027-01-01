final class Sub: Tagged { var extra = 2; init() { super.init(tag: "t") }; override var label: String { super.label + "!" } }
func run() { let s = Sub(); print(s.area(), s.label, s.extra, (s as Shape).area()) }
