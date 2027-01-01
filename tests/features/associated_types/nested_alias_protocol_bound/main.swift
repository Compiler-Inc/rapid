print(String(decodingBytes: [UInt8](arrayLiteral: 104, 105), as: UTF8.self))
print(codeUnitSize(UTF8.self), codeUnitSize(UTF16.self))
