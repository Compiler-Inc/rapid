// fuzz: written
public protocol P0 {}
public protocol A1: P0 {}
public protocol B1: P0 {}
public protocol P1: A1, B1 {}
public protocol A2: P1 {}
public protocol B2: P1 {}
public protocol P2: A2, B2 {}
public protocol A3: P2 {}
public protocol B3: P2 {}
public protocol P3: A3, B3 {}
public protocol A4: P3 {}
public protocol B4: P3 {}
public protocol P4: A4, B4 {}
public protocol A5: P4 {}
public protocol B5: P4 {}
public protocol P5: A5, B5 {}
public protocol A6: P5 {}
public protocol B6: P5 {}
public protocol P6: A6, B6 {}
public protocol A7: P6 {}
public protocol B7: P6 {}
public protocol P7: A7, B7 {}
public protocol A8: P7 {}
public protocol B8: P7 {}
public protocol P8: A8, B8 {}
public protocol A9: P8 {}
public protocol B9: P8 {}
public protocol P9: A9, B9 {}
public protocol A10: P9 {}
public protocol B10: P9 {}
public protocol P10: A10, B10 {}
public protocol A11: P10 {}
public protocol B11: P10 {}
public protocol P11: A11, B11 {}
public protocol A12: P11 {}
public protocol B12: P11 {}
public protocol P12: A12, B12 {}
public protocol A13: P12 {}
public protocol B13: P12 {}
public protocol P13: A13, B13 {}
public protocol A14: P13 {}
public protocol B14: P13 {}
public protocol P14: A14, B14 {}
public protocol A15: P14 {}
public protocol B15: P14 {}
public protocol P15: A15, B15 {}
public protocol A16: P15 {}
public protocol B16: P15 {}
public protocol P16: A16, B16 {}
public protocol A17: P16 {}
public protocol B17: P16 {}
public protocol P17: A17, B17 {}
public protocol A18: P17 {}
public protocol B18: P17 {}
public protocol P18: A18, B18 {}
public protocol A19: P18 {}
public protocol B19: P18 {}
public protocol P19: A19, B19 {}
public protocol A20: P19 {}
public protocol B20: P19 {}
public protocol P20: A20, B20 {}
public protocol A21: P20 {}
public protocol B21: P20 {}
public protocol P21: A21, B21 {}
public protocol A22: P21 {}
public protocol B22: P21 {}
public protocol P22: A22, B22 {}
public protocol A23: P22 {}
public protocol B23: P22 {}
public protocol P23: A23, B23 {}
public protocol A24: P23 {}
public protocol B24: P23 {}
public protocol P24: A24, B24 {}
public struct S<T>: P24 {}
