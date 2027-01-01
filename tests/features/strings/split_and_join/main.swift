let record = Record(line: "4,,blue,-9,")
print(record.fields, record.fields.count, record.line)
print(words("  two   spaces here "), words("").count)
if let pair = keyValue("path=/a=b") { print(pair.key, pair.value) }
print(keyValue("nothing") == nil)
print(reversedWords("the quick grey cat"))
print(swappedColumns("a,b,c\n1,2\n\nlast"))
print(numberSum("3 apples, -20 pears; 145 plums"), numberSum("none"), numberSum("5-6"))
print(initials("Grace Maria Lund"), ["x"].joined(separator: "--"), [String]().joined(separator: "--").isEmpty)
