import Foundation
func makeTime() -> Int32 {
    let t = tm(
        tm_sec: 1, tm_min: 2, tm_hour: 3, tm_mday: 4, tm_mon: 5, tm_year: 120,
        tm_wday: -1, tm_yday: -1, tm_isdst: 0, tm_gmtoff: 0, tm_zone: nil
    )
    return t.tm_sec + t.tm_min + t.tm_hour
}
print(makeTime())
