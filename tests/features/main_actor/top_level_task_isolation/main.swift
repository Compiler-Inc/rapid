var sharedCounter = initialCounter()
let t = Task { sharedCounter += 1 }
_ = await t.value
print(sharedCounter)
