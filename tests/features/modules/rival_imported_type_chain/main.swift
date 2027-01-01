import LibA
import LibB

struct Item: PlainDecodable {}

print(Decoder().decode(Item.self, from: "ok"))
