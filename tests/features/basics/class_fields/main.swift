let meter = Meter(total: -20)
let alias = meter
feed(meter, times: 4)
alias.add(1)
print(meter.total, alias.total)
