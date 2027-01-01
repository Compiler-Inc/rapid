let entries = [
    Entry(code: 7, title: "rent", amount: -812.5, flags: 255),
    Entry(code: 12345, title: "gift", amount: 40.0625, flags: 0xdeadbeef),
]
print(table(entries))
print(clockText(seconds: 59), clockText(seconds: 754), clockText(seconds: 36_061), clockText(seconds: -3_725))
