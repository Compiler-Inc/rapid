print(await Task.detached { await calls() }.value)
print(await Task.detached { await more() }.value)
