# Fonts of the PC software

| File | Font | Licence | Use |
|---|---|---|---|
| `NotoSans-Regular.ttf` | Noto Sans | SIL Open Font License 1.1 (`OFL.txt`) | modern skin: text |
| `NotoSans-Bold.ttf` | Noto Sans Bold | OFL 1.1 | Windows 3.11 skin: all text (bold, like the "System" font); modern skin: titles |
| `NotoSansMono-Regular.ttf` | Noto Sans Mono | OFL 1.1 | register console, hex views, log (both skins) |

Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic).
The files are unmodified copies; they cover Latin, Cyrillic and Greek (plan section 7: EN, RU).

The Windows 3.11 skin renders them with FreeType in **monochrome, hinted** mode at
integer pixel sizes (13 px × the integer UI scale), so the glyphs are crisp pixels like a
bitmap font. No Microsoft font, icon or bitmap is used (SOFTWARE_PLAN.md 6.2, risk SR7).
A project-drawn bitmap font can replace them later without code changes (skin font table).
