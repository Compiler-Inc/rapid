import Palette

func color(_ style: paint_style_t) -> Int32 {
    encode_color(style)
}

print(color(.cold), color(.warm_blue), color(.hot), Matte.rawValue)
