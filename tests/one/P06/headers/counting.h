/* What a constant of an enum is that stands behind another one, and the type of each while the enum is not finished. */
enum { SevenF = 0x7fffffff, BehindSevenF, BehindThat };
enum { EightF = 0xffffffff, BehindEightF };
enum { NearEightF = 0xfffffffe, BehindNear };
enum { MinusOne = -1, BehindMinus, FarUp = 0x7fffffff, BehindFarUp };
enum { FiveU = 5u, UnderFive = FiveU - 6, FiveL = 5L, UnderFiveL = FiveL - 6 };
enum { BigU = 0x80000000u, UnderBig = BigU - 0x80000001u, Again = 0 };
enum : unsigned { FixedFive = 5, FixedLess = FixedFive - 6 > 0, FixedTop = 0xffffffff };
enum : unsigned char { SmallTop = 255, SmallSum = SmallTop + 1 > 255 };
enum : long { LongTop = 0x7fffffffffffffff, LongLess = -1 };
enum Low { LowSmall = 1, LowBig = 0x80000000, LowMore };
enum Mid { MidMinus = -1, MidBig = 0x80000000 };
enum { NextToLast = 0x7ffffffffffffffe, VeryLast };
enum { NoSignTop = 0xfffffffffffffffe, NoSignLast };
enum { NoRoom = 0x7fffffff + 0L, NoRoomNext, Less = NoRoomNext - 0x80000001 };
