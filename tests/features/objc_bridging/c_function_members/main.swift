import CoreGraphics

let red = CGColor(red: 1, green: 0.25, blue: 0, alpha: 1)
if let context = makeContext(8, 6) {
    paint(context, red)
    print(firstByte(context), context.width)
    if let image = context.makeImage() {
        print(sizes(image).prefix(3))
        print(cut(image, to: CGRect(x: 0, y: 0, width: 3, height: 2)).map(sizes)?.prefix(2) ?? [])
        print(cut(image, to: CGRect(x: 90, y: 0, width: 3, height: 2)) == nil)
    }
}
print(parts(red), faded(red).map(parts) ?? [])
let rect = CGRect(x: 1, y: 2, width: 10, height: 20)
print(box(round(rect)), box(plain(rect)), isEmpty(plain(rect)), isEmpty(CGMutablePath()))
print(grown(plain(rect)).map(box) ?? .zero)
print(isSRGB(CGColorSpace(name: CGColorSpace.sRGB)!), isSRGB(CGColorSpaceCreateDeviceGray()), same(CGColorSpaceCreateDeviceCMYK()))
