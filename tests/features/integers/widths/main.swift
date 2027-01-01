let packets = edges()
for packet in packets {
    print(packet.a, packet.b, packet.c, packet.d, packet.e, packet.f, packet.g, packet.h)
    print(signedSum(packet), unsignedSum(packet))
}
print(compare(packets[0], packets[1]))
print(compare(packets[1], packets[2]))
print(average(-128, -127, 255, -1000), average(127, 126, 200, 9))
