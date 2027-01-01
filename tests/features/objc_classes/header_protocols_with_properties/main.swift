import Foundation

let job = Job()
job.step(2)
print(done(job), done("job"), isObject(job), isObject(3))
var count: UInt32 = 0
let list = protocol_copyPropertyList(NSProtocolFromString("NSProgressReporting")!, &count)
for i in 0..<Int(count) { print(String(cString: property_getName(list![i])), String(cString: property_getAttributes(list![i])!)) }
print(reporter(job)?.hash == job.hash, job.conforms(to: ProgressReporting.self))
