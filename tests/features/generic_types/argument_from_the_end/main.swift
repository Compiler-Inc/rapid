let token = Token(4)
print(taken(token).n, read(token).n, later(token).n, known(token))
let pointer = UnsafeRawPointer(Unmanaged.passUnretained(token).toOpaque())
print(fromPointer(pointer) === token, asArgument(pointer))
