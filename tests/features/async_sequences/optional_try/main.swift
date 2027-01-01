print(await quiet(3) as Any)
print(await first(3) as Any, await first(1) as Any)
print(await inClosure(9))
print(await inClosure(2))
