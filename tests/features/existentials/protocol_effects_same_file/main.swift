let doing: any Doing = Runner(position: 5)
print(doing.go(1), (doing as Any) is any Doing)
try doing.stop()
