import Foundation

call(Counter())
call(DoubleCounter())
call(Plain())
let counter = Counter()
show(counter.responds(to: #selector(Counter.twice)))
show(counter.responds(to: NSSelectorFromString("sumOf:and:")))

// Every call is a message: after the exchange each selector finds the code of the other method.
let total = class_getInstanceMethod(Counter.self, #selector(Counter.total))!
let twice = class_getInstanceMethod(Counter.self, #selector(Counter.twice))!
counter.add(1)
method_exchangeImplementations(total, twice)
show(counter.twice())
