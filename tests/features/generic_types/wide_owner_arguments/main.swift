let record = Record<Int, Int, Int, Int, Int, Int, Int, Int, Bool, String>(flag: true, value: "tail")
let other = Record<Int, Int, Int, Int, Int, Int, Int, Int, String, Bool>.pair("next", false)
print(record.flag, record.last(), other.flag, other.last())

func read(_ choice: Choice<Int, Int, Int, Int, Int, Int, Int, Int, Bool, String>) -> String {
    switch choice {
    case let .item(flag, text): return flag ? text : "empty"
    }
}
print(read(.item(true, "value")), read(.item(false, "ignored")))

let number = Scope<Int, Int, Int, Int, Int, Int, Int, Int>.Item(value: 23)
let text = Scope<Int, Int, Int, Int, Int, Int, Int, Int>.Item(value: "nested")
print(number.value, text.value)
