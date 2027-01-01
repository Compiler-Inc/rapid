let invoice = Invoice(id: 9001, amounts: [12.5, -2.25, 100], priority: -5)
let memo = Memo(id: 17, title: "picnic")
print(invoice.header())
print(memo.header())
print(invoice.pay(reference: "bank transfer of the third of May"))
print(invoice.header())
for line in archive([invoice, memo, Document(id: -1, title: "")]) { print(line) }
print(invoice.save(), memo.save(), invoice.amounts, invoice.title)
