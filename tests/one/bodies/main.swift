// Calls every function of uses.swift and prints what it gives. Compiled by stock.
import Foundation

print("bytes", bytes())
print("bytesOfSequence", bytesOfSequence())
print("grouping", grouping())
print("merging", merging(), mergingThrows())
print("temporary", temporary())
print("tasks", await tasks(), await tasksOfActor())
print("pairs", pairs(["a": 1, "b": 2, "c": 3]), pairsOfGeneric())
print("selfInClosures", selfInClosures(), selfInClosuresOfObject())
print("memberWhere", memberWhere())
print("loose", loose(), looseOptional())
print("specialized", specialized(4), specialized("s"))
print("metatypes", metatypes(5), metatypes("t"))
