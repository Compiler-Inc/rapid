let log = Log()
print(await log.loosely(), await log.looselyLater(), await log.unmanaged())
print(await isShort(log), await isShort(Log()), await countLazily(log))
for line in await order() { print(line) }
