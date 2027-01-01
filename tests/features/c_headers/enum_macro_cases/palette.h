#define SWIFT_ENUM(Type, Name) enum Name Name##_t; enum Name
#define COLOR_ENUM(Name) SWIFT_ENUM(int, Name)

typedef COLOR_ENUM(paint_style) {
    paint_style_cold = 4,
    paint_style_warm_blue = 11,
    paint_style_hot = 9
};

static inline int encode_color(paint_style_t style) {
    return (int)style;
}

enum Finish { Matte = 1, Glossy = 2 };
