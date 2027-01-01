print(describeFixed(Float(4.0)))
print(describeFixed(Double(8.0)))
if #available(macOS 11.0, *) {
    print(describeFixed(Float16(2.0)))
}
