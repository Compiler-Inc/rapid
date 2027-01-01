var decimal = 0
var hexadecimal = 0
for byte in 0...255 {
    let kind = classify(Int32(byte))
    if kind.decimal { decimal += 1 }
    if kind.hexadecimal { hexadecimal += 1 }
}
print(decimal, hexadecimal)
print(classify(57).decimal, classify(58).decimal)
print(classify(70).hexadecimal, classify(71).hexadecimal)
let (lower, upper) = changeCase(65, 122)
print(lower, upper)
