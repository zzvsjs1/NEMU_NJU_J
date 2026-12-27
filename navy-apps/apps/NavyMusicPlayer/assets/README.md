# NavyMusicPlayer fonts

[Player](../README.md) · [播放器](../README.zh-CN.md)

The player uses two bitmap fonts. Normal builds use the files in this directory
and require neither FreeType nor the original font files.

| Bitmap | Upstream source | Use | Licence |
| --- | --- | --- | --- |
| [`dm-sans.4bpp`](dm-sans.4bpp) | [DM Sans Variable 4.004](https://github.com/googlefonts/dm-fonts/blob/d0520ba03bd780f5dccb3024854463d44f699b78/Sans/fonts/variable/DMSans%5Bopsz,wght%5D.ttf) | Printable ASCII at six sizes | [DM Sans OFL](https://github.com/googlefonts/dm-fonts/blob/d0520ba03bd780f5dccb3024854463d44f699b78/Sans/OFL.txt) |
| [`noto.2bpp`](noto.2bpp) | [Noto Sans CJK JP Regular 2.004](https://github.com/notofonts/noto-cjk/blob/Sans2.004/Sans/OTF/Japanese/NotoSansCJKjp-Regular.otf) | Additional Unicode glyphs in 16×16 cells | [Noto CJK OFL](https://github.com/notofonts/noto-cjk/blob/Sans2.004/LICENSE) |

## Distribution

Both upstream licences allow redistribution with software. Rasterising and subsetting
the fonts produces modified versions under the [SIL Open Font License 1.1](https://openfontlicense.org/open-font-license-official-text/).
Neither release declares a Reserved Font Name.

- Keep [OFL.txt](OFL.txt) with the bitmaps. It contains the copyright notices for both fonts and the full licence.
  The fonts remain under the OFL and may not be sold on their own.
- [font.S](font.S) embeds the bitmaps and notices in the executable. Include readable
  copies of [OFL.txt](OFL.txt) and [COPYING.Xiph](COPYING.Xiph) with binary and disk image
  releases. The latter covers the [FLAC decoder](../../../libs/libflac/Makefile).

## Reproduce the bitmaps

Download the linked font files into this directory. With a C compiler, `pkg-config`
and the FreeType development files installed, run the following here in Bash.
FreeType 2.13.2 reproduces both bitmaps byte for byte. Other versions may rasterise differently.

```bash
mkdir -p build
cc -std=c17 -O2 pack.c $(pkg-config --cflags --libs freetype2) -o build/pack
cc -std=c17 -O2 pack-unicode.c $(pkg-config --cflags --libs freetype2) -o build/pack-unicode
build/pack 'DMSans[opsz,wght].ttf' > build/dm-sans.4bpp
build/pack-unicode NotoSansCJKjp-Regular.otf > build/noto.2bpp
cmp build/dm-sans.4bpp dm-sans.4bpp
cmp build/noto.2bpp noto.2bpp
```

Each `cmp` is silent on success. The generated files stay in `build/` for inspection.
