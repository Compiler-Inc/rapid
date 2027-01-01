import Darwin
import Records

func read(_ value: UnsafePointer<timeval>?) -> Int {
    value?.pointee.tv_sec ?? 0
}

var stamp = timeval()
stamp.tv_sec = 41
withUnsafeMutablePointer(to: &stamp) { ptr in
    var row = Row()
    row.stamp = ptr
    row.limit = UnsafePointer(ptr)
    let handle: OpaquePointer? = row.handle
    print(handle == nil)
    print(read(row.limit))
    row.stamp?.pointee.tv_sec += 1
}
print(stamp.tv_sec)

func delay(_ input: linger) -> Int32 { input.l_linger }
var timer = Records.linger()
timer.l_linger = 13
print(delay(timer))
